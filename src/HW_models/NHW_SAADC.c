/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * SAADC - Successive approximation analog-to-digital converter
 * https://docs.nordicsemi.com/bundle/ps_nrf52833/page/saadc.html
 *
 * Converts the voltages of the enabled channels, read from the AIN model (NHW_AIN.c), which
 * tests set through the cheat interface, and stores the results in RAM with EasyDMA.
 *
 * Notes:
 *  * A channel is enabled when its PSELP is not NC. When several channels are enabled
 *    (scan mode), one SAMPLE task converts each of them, in channel order.
 *  * The inputs can be AIN0..7, VDD, and VDDH/5 (VDDHDIV5) in SOCs which have it.
 *    In single-ended mode V(N) is 0V and PSELN is ignored. In differential mode, a PSELN set
 *    to NC is taken as 0V (with a warning).
 *  * The result is [V(P) - V(N)] * GAIN/REFERENCE * 2^(RESOLUTION - m), with m = 0 for
 *    single-ended and 1 for differential channels, rounded down, and saturated to
 *    [-2^(RESOLUTION-1), 2^(RESOLUTION-1)-1] in differential mode, and to
 *    [-2^RESOLUTION, 2^RESOLUTION-1] in single-ended mode (this negative limit is an
 *    assumption of the model).
 *    The offset, gain error, DNL/INL, noise and source impedance are not modeled, and
 *    RESP/RESN have no effect.
 *  * Each channel takes its acquisition time (CH[n].CONFIG.TACQ) plus NHW_SAADC_t_CONV.
 *    At the end of that time the input voltage is read, the result is stored in RAM, and
 *    DONE and RESULTDONE are generated, followed by END if the result buffer is then full.
 *    (The real HW pipelines the channels of a scan, so a scan is a bit faster.)
 *  * START latches RESULT.PTR and RESULT.MAXCNT, and generates STARTED right away.
 *  * STOP stops an ongoing scan, and right away generates END if the result buffer was still
 *    in use (START without END yet), and always STOPPED.
 *  * SAMPLE is ignored if a scan is ongoing, and also (with a warning) if no result buffer
 *    was STARTED.
 *  * Disabling the peripheral (ENABLE = 0) stops it, without generating any event.
 *  * Not supported yet (an error is raised if used): offset calibration (CALIBRATEOFFSET),
 *    oversampling, burst mode, and continuous sampling with the internal timer
 *    (SAMPLERATE.MODE = Timers).
 *    The LIMITH/LIMITL events are not generated (a warning is printed if their interrupts
 *    are enabled).
 *  * Only PPI is supported (no DPPI).
 */

#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "bs_tracing.h"
#include "nsi_tasks.h"
#include "nsi_hws_models_if.h"
#include "nsi_hw_scheduler.h"
#include "NHW_common_types.h"
#include "NHW_config.h"
#include "NHW_templates.h"
#include "NHW_SAADC.h"
#include "NHW_AIN.h"
#include "NHW_peri_types.h"
#include "NHW_xPPI.h"
#include "irq_ctrl.h"

#if NHW_SAADC_TOTAL_INST > 1
#error "This model only supports 1 instance so far"
#endif
#if NHW_HAS_DPPI
#error "This model does not support DPPI yet"
#endif

NRF_SAADC_Type NRF_SAADC_regs;

#define SAADC_N_CH (sizeof(NRF_SAADC_regs.CH) / sizeof(NRF_SAADC_regs.CH[0]))
#define SAADC_CH_CONFIG_RESET 0x00020000
#define SAADC_CH_LIMIT_RESET  0x7FFF8000
#define SAADC_RESOLUTION_RESET 0x00000001
/* All the CH[n].LIMITH/LIMITL interrupt enable bits */
#define SAADC_INT_LIMITS_MSK (((1UL << (2 * SAADC_N_CH)) - 1) << SAADC_INTEN_CH0LIMITH_Pos)

static bs_time_t Timer_SAADC = TIME_NEVER; /* Time when the conversion of the current channel ends */

static struct {
  bool dma_active;  /* A result buffer was STARTED, and has not ENDed yet */
  uint32_t ptr;     /* RESULT.PTR latched at START */
  uint32_t maxcnt;  /* RESULT.MAXCNT latched at START */
  bool busy;        /* A scan is ongoing */
  uint scan_ch;     /* Channel being converted (when busy) */
} saadc_st;

/* The interrupt enable mask is kept in NRF_SAADC_regs.INTEN */

static void nhw_saadc_init(void) {
  memset(&NRF_SAADC_regs, 0, sizeof(NRF_SAADC_regs));
  for (uint ch = 0; ch < SAADC_N_CH; ch++) {
    NRF_SAADC_regs.CH[ch].CONFIG = SAADC_CH_CONFIG_RESET;
    NRF_SAADC_regs.CH[ch].LIMIT = SAADC_CH_LIMIT_RESET;
  }
  NRF_SAADC_regs.RESOLUTION = SAADC_RESOLUTION_RESET;
  memset(&saadc_st, 0, sizeof(saadc_st));
  Timer_SAADC = TIME_NEVER;
}

NSI_TASK(nhw_saadc_init, HW_INIT, 100);

static bool saadc_is_enabled(void) {
  return (NRF_SAADC_regs.ENABLE & SAADC_ENABLE_ENABLE_Msk) == SAADC_ENABLE_ENABLE_Enabled;
}

static bool saadc_ch_is_enabled(uint ch) {
  return ((NRF_SAADC_regs.CH[ch].PSELP & SAADC_CH_PSELP_PSELP_Msk) >> SAADC_CH_PSELP_PSELP_Pos)
         != SAADC_CH_PSELP_PSELP_NC;
}

/* First enabled channel from <ch> (included), or SAADC_N_CH if there is none */
static uint saadc_next_enabled_ch(uint ch) {
  for (; ch < SAADC_N_CH; ch++) {
    if (saadc_ch_is_enabled(ch)) {
      return ch;
    }
  }
  return SAADC_N_CH;
}

/* Time a channel takes: acquisition + conversion */
static bs_time_t saadc_ch_time(uint ch) {
  static const bs_time_t tacq[] = {3, 5, 10, 15, 20, 40}; /* microseconds */
  uint32_t i = (NRF_SAADC_regs.CH[ch].CONFIG & SAADC_CH_CONFIG_TACQ_Msk)
               >> SAADC_CH_CONFIG_TACQ_Pos;

  if (i >= sizeof(tacq) / sizeof(tacq[0])) {
    bs_trace_error_time_line("SAADC: CH[%u].CONFIG.TACQ = %u is a reserved value\n", ch, i);
  }
  return tacq[i] + NHW_SAADC_t_CONV;
}

/* Voltage of the input selected by a PSELP or PSELN value (both have the same encoding) */
static double saadc_input_voltage(uint32_t psel, uint ch) {
  if ((psel >= SAADC_CH_PSELP_PSELP_AnalogInput0) && (psel <= SAADC_CH_PSELP_PSELP_AnalogInput7)) {
    return nhw_ain_get_voltage(psel - SAADC_CH_PSELP_PSELP_AnalogInput0);
  }
  if (psel == SAADC_CH_PSELP_PSELP_VDD) {
    return nhw_ain_get_vdd();
  }
#if defined(SAADC_CH_PSELP_PSELP_VDDHDIV5) && NHW_AIN_HAS_VDDH
  if (psel == SAADC_CH_PSELP_PSELP_VDDHDIV5) {
    return nhw_ain_get_vddh() / 5;
  }
#endif
  bs_trace_error_time_line("SAADC: CH[%u] input selection %u is a reserved value\n", ch, psel);
  return 0; /* Unreachable */
}

/* Round down to an integer (without needing libm) */
static int32_t saadc_floor(double v) {
  int32_t i = (int32_t)v;

  if ((double)i > v) {
    i--;
  }
  return i;
}

/* Convert channel <ch>: the value which will be stored in RAM */
static int16_t saadc_convert(uint ch) {
  static const double gains[] = {1.0/6, 1.0/5, 1.0/4, 1.0/3, 1.0/2, 1, 2, 4};
  static bool pseln_nc_warned;
  uint32_t config = NRF_SAADC_regs.CH[ch].CONFIG;
  double gain = gains[(config & SAADC_CH_CONFIG_GAIN_Msk) >> SAADC_CH_CONFIG_GAIN_Pos];
  double ref;
  bool diff = ((config & SAADC_CH_CONFIG_MODE_Msk) >> SAADC_CH_CONFIG_MODE_Pos)
              == SAADC_CH_CONFIG_MODE_Diff;
  uint32_t res_val = (NRF_SAADC_regs.RESOLUTION & SAADC_RESOLUTION_VAL_Msk)
                     >> SAADC_RESOLUTION_VAL_Pos;
  double v_p, v_n = 0;
  int bits; /* Resolution - m */

  if (((config & SAADC_CH_CONFIG_REFSEL_Msk) >> SAADC_CH_CONFIG_REFSEL_Pos)
      == SAADC_CH_CONFIG_REFSEL_Internal) {
    ref = NHW_SAADC_V_REF_INTERNAL;
  } else {
    ref = nhw_ain_get_vdd() / 4;
  }

  if (res_val > SAADC_RESOLUTION_VAL_14bit) {
    bs_trace_error_time_line("SAADC: RESOLUTION = %u is a reserved value\n", res_val);
  }
  bits = 8 + 2 * res_val - (diff ? 1 : 0);

  v_p = saadc_input_voltage((NRF_SAADC_regs.CH[ch].PSELP & SAADC_CH_PSELP_PSELP_Msk)
                            >> SAADC_CH_PSELP_PSELP_Pos, ch);
  if (diff) {
    uint32_t pseln = (NRF_SAADC_regs.CH[ch].PSELN & SAADC_CH_PSELN_PSELN_Msk)
                     >> SAADC_CH_PSELN_PSELN_Pos;
    if (pseln == SAADC_CH_PSELN_PSELN_NC) {
      if (!pseln_nc_warned) {
        bs_trace_warning_time_line("SAADC: CH[%u] in differential mode with PSELN = NC, "
                                   "taking V(N) as 0V\n", ch);
        pseln_nc_warned = true;
      }
    } else {
      v_n = saadc_input_voltage(pseln, ch);
    }
  }

  double result = (v_p - v_n) * gain / ref * (double)(1L << bits);
  double max = (double)((1L << bits) - 1);
  double min = -(double)(1L << bits);

  if (result > max) {
    result = max;
  } else if (result < min) {
    result = min;
  }
  return (int16_t)saadc_floor(result);
}

/* Raise an error if a not yet supported feature is used */
static void saadc_check_unsupported(void) {
  if (NRF_SAADC_regs.OVERSAMPLE & SAADC_OVERSAMPLE_OVERSAMPLE_Msk) {
    bs_trace_error_time_line("SAADC: Oversampling is not supported by this model yet\n");
  }
  if (((NRF_SAADC_regs.SAMPLERATE & SAADC_SAMPLERATE_MODE_Msk) >> SAADC_SAMPLERATE_MODE_Pos)
      == SAADC_SAMPLERATE_MODE_Timers) {
    bs_trace_error_time_line("SAADC: Continuous sampling with the internal timer "
                             "(SAMPLERATE.MODE = Timers) is not supported by this model yet\n");
  }
  for (uint ch = 0; ch < SAADC_N_CH; ch++) {
    if (saadc_ch_is_enabled(ch) && (NRF_SAADC_regs.CH[ch].CONFIG & SAADC_CH_CONFIG_BURST_Msk)) {
      bs_trace_error_time_line("SAADC: Burst mode (CH[%u]) is not supported by this model yet\n",
                               ch);
    }
  }
}

static void nhw_SAADC_eval_interrupt(uint inst) {
  static bool saadc_int_line[NHW_SAADC_TOTAL_INST]; /* Is the SAADC currently driving its interrupt line high */
  /* Mapping of peripheral instance to {int controller instance, int number} */
  static struct nhw_irq_mapping nhw_saadc_irq_map[NHW_SAADC_TOTAL_INST] = NHW_SAADC_INT_MAP;
  static bool limits_warned;
  uint32_t inten = NRF_SAADC_regs.INTEN;
  bool new_int_line = false;

  NHW_CHECK_INTERRUPT_si(SAADC, STARTED, inten)
  NHW_CHECK_INTERRUPT_si(SAADC, END, inten)
  NHW_CHECK_INTERRUPT_si(SAADC, DONE, inten)
  NHW_CHECK_INTERRUPT_si(SAADC, RESULTDONE, inten)
  NHW_CHECK_INTERRUPT_si(SAADC, CALIBRATEDONE, inten)
  NHW_CHECK_INTERRUPT_si(SAADC, STOPPED, inten)
  for (uint ch = 0; ch < SAADC_N_CH; ch++) {
    if (NRF_SAADC_regs.EVENTS_CH[ch].LIMITH &&
        (inten & (1UL << (SAADC_INTEN_CH0LIMITH_Pos + 2 * ch)))) {
      new_int_line = true;
    }
    if (NRF_SAADC_regs.EVENTS_CH[ch].LIMITL &&
        (inten & (1UL << (SAADC_INTEN_CH0LIMITL_Pos + 2 * ch)))) {
      new_int_line = true;
    }
  }

  if (!limits_warned && (inten & SAADC_INT_LIMITS_MSK)) {
    bs_trace_warning_time_line("SAADC: The LIMITH/LIMITL events are not modeled yet, they will "
                               "never be generated\n");
    limits_warned = true;
  }

  hw_irq_ctrl_toggle_level_irq_line_if(&saadc_int_line[inst],
                                       new_int_line,
                                       &nhw_saadc_irq_map[inst]);
}

static NHW_SIGNAL_EVENT_si(SAADC, STARTED)
static NHW_SIGNAL_EVENT_si(SAADC, END)
static NHW_SIGNAL_EVENT_si(SAADC, DONE)
static NHW_SIGNAL_EVENT_si(SAADC, RESULTDONE)
static NHW_SIGNAL_EVENT_si(SAADC, STOPPED)

/* Start the conversion of channel <ch> */
static void saadc_start_ch(uint ch) {
  saadc_st.busy = true;
  saadc_st.scan_ch = ch;
  NRF_SAADC_regs.STATUS = SAADC_STATUS_STATUS_Busy;
  Timer_SAADC = nsi_hws_get_time() + saadc_ch_time(ch);
  nsi_hws_find_next_event();
}

/* Abort an ongoing scan (if any), without generating any event */
static void saadc_cancel_scan(void) {
  saadc_st.busy = false;
  NRF_SAADC_regs.STATUS = SAADC_STATUS_STATUS_Ready;
  if (Timer_SAADC != TIME_NEVER) {
    Timer_SAADC = TIME_NEVER;
    nsi_hws_find_next_event();
  }
}

void nhw_SAADC_TASK_START(void) {
  if (!saadc_is_enabled()) {
    bs_trace_warning_time_line("SAADC: START triggered while the peripheral is disabled, "
                               "ignored\n");
    return;
  }
  saadc_st.ptr = NRF_SAADC_regs.RESULT.PTR;
  saadc_st.maxcnt = NRF_SAADC_regs.RESULT.MAXCNT & SAADC_RESULT_MAXCNT_MAXCNT_Msk;
  saadc_st.dma_active = true;
  NRF_SAADC_regs.RESULT.AMOUNT = 0;
  if (saadc_st.maxcnt == 0) {
    bs_trace_warning_time_line("SAADC: START triggered with RESULT.MAXCNT = 0\n");
  }
  nhw_SAADC_signal_EVENTS_STARTED(0);
}

void nhw_SAADC_TASK_SAMPLE(void) {
  if (!saadc_is_enabled()) {
    bs_trace_warning_time_line("SAADC: SAMPLE triggered while the peripheral is disabled, "
                               "ignored\n");
    return;
  }
  if (saadc_st.busy) {
    return;
  }
  if (!saadc_st.dma_active) {
    bs_trace_warning_time_line("SAADC: SAMPLE triggered without a result buffer (START), "
                               "ignored\n");
    return;
  }
  saadc_check_unsupported();

  uint ch = saadc_next_enabled_ch(0);

  if (ch >= SAADC_N_CH) {
    bs_trace_warning_time_line("SAADC: SAMPLE triggered without any channel enabled, "
                               "ignored\n");
    return;
  }
  saadc_start_ch(ch);
}

void nhw_SAADC_TASK_STOP(void) {
  bool end = saadc_st.dma_active;

  saadc_st.dma_active = false;
  saadc_cancel_scan();
  if (end) {
    nhw_SAADC_signal_EVENTS_END(0);
  }
  nhw_SAADC_signal_EVENTS_STOPPED(0);
}

void nhw_SAADC_TASK_CALIBRATEOFFSET(void) {
  bs_trace_error_time_line("SAADC: Offset calibration (CALIBRATEOFFSET) is not supported by "
                           "this model yet\n");
}

/* The conversion of the current channel has ended */
static void nhw_saadc_timer_triggered(void) {
  uint ch = saadc_st.scan_ch;
  int16_t result = saadc_convert(ch);
  bool end = false;

  if (saadc_st.dma_active && (NRF_SAADC_regs.RESULT.AMOUNT < saadc_st.maxcnt)) {
    ((int16_t *)(uintptr_t)saadc_st.ptr)[NRF_SAADC_regs.RESULT.AMOUNT] = result;
    NRF_SAADC_regs.RESULT.AMOUNT++;
    if (NRF_SAADC_regs.RESULT.AMOUNT >= saadc_st.maxcnt) {
      saadc_st.dma_active = false;
      end = true;
    }
  }

  /*
   * Update the state before signaling the events, as through the PPI they may trigger
   * this peripheral tasks
   */
  uint next_ch = saadc_next_enabled_ch(ch + 1);

  if (next_ch < SAADC_N_CH) {
    saadc_start_ch(next_ch);
  } else {
    saadc_st.busy = false;
    NRF_SAADC_regs.STATUS = SAADC_STATUS_STATUS_Ready;
    Timer_SAADC = TIME_NEVER;
    nsi_hws_find_next_event();
  }

  nhw_SAADC_signal_EVENTS_DONE(0);
  nhw_SAADC_signal_EVENTS_RESULTDONE(0);
  if (end) {
    nhw_SAADC_signal_EVENTS_END(0);
  }
}

NSI_HW_EVENT(Timer_SAADC, nhw_saadc_timer_triggered, 50);

void nhw_SAADC_regw_sideeffects_ENABLE(void) {
  if (!saadc_is_enabled()) {
    saadc_st.dma_active = false;
    saadc_cancel_scan();
  }
}

NHW_SIDEEFFECTS_INTEN(SAADC, NRF_SAADC_regs., NRF_SAADC_regs.INTEN)
NHW_SIDEEFFECTS_INTSET_si(SAADC, NRF_SAADC_regs., NRF_SAADC_regs.INTEN)
NHW_SIDEEFFECTS_INTCLR_si(SAADC, NRF_SAADC_regs., NRF_SAADC_regs.INTEN)

NHW_SIDEEFFECTS_EVENTS(SAADC)

NHW_SIDEEFFECTS_TASKS_si(SAADC, START)
NHW_SIDEEFFECTS_TASKS_si(SAADC, SAMPLE)
NHW_SIDEEFFECTS_TASKS_si(SAADC, STOP)
NHW_SIDEEFFECTS_TASKS_si(SAADC, CALIBRATEOFFSET)
