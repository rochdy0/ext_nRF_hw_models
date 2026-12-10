/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * COMP - Comparator
 * https://docs.nordicsemi.com/bundle/ps_nrf52833/page/comp.html
 *
 * Compares the voltage of an analog input (VIN+, selected by PSEL) against VIN-, which is:
 *  * In differential mode: another analog input (selected by EXTREFSEL)
 *  * In single-ended mode: a fraction of VREF set by the reference ladder (TH register),
 *    where VREF is an internal reference (1.2V, 1.8V, 2.4V), VDD, or an analog input
 *    (selected by EXTREFSEL), as selected by REFSEL.
 * The voltages are read from the AIN model (NHW_AIN.c), which tests set through the cheat
 * interface. The AIN model notifies this model each time one of those voltages changes.
 *
 * Notes:
 *  * The startup time (START -> READY) is modeled as NHW_COMP_t_INT_REF_START when an
 *    internal reference (1.2V, 1.8V, 2.4V) is used, and as NHW_COMP_t_COMP_START otherwise
 *    (VDD or external reference, or differential mode).
 *  * The comparator output is evaluated when READY is generated (no UP/DOWN/CROSS event is
 *    generated for the initial state), and then each time an input voltage changes.
 *    UP/DOWN/CROSS are generated instantaneously, at the time the voltage changes
 *    (the propagation delay of the real HW, which depends on MODE.SP, is not modeled).
 *    MODE.SP has no effect.
 *  * In single-ended mode the output starts as BELOW, so the first threshold is VUP
 *    ((THUP+1)/64*VREF). When the output is ABOVE, the threshold is VDOWN
 *    ((THDOWN+1)/64*VREF). HYST is ignored.
 *  * In differential mode, when HYST is enabled, the upward crossing level is
 *    VIN- + NHW_COMP_V_DIFFHYST/2, and the downward one is VIN- - NHW_COMP_V_DIFFHYST/2.
 *    Without hysteresis, VIN+ > VIN- gives ABOVE.
 *  * The input offset and the internal reference error are not modeled.
 *  * Changing PSEL, REFSEL, EXTREFSEL, TH, MODE or HYST while the comparator is running is not
 *    allowed by the spec. The model does not check it, and will just take the new
 *    configuration into account the next time it evaluates the comparator.
 *  * Disabling the peripheral (ENABLE = 0) while it is running stops it, without generating
 *    any event (a warning is printed, as the spec does not allow it).
 *  * In real HW the COMP and LPCOMP share the same registers (and peripheral ID), and only
 *    one of them can be used at a time. In these models they have separate registers.
 *    Starting one while the other is enabled is reported with a warning.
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
#include "NHW_COMP.h"
#include "NHW_AIN.h"
#include "NHW_peri_types.h"
#include "NHW_xPPI.h"
#include "irq_ctrl.h"
#if defined(NHW_LPCOMP_TOTAL_INST)
#include "NHW_LPCOMP.h"
#endif

#if NHW_COMP_TOTAL_INST > 1
#error "This model only supports 1 instance so far"
#endif
#if NHW_HAS_DPPI
#error "This model does not support DPPI yet"
#endif

NRF_COMP_Type NRF_COMP_regs;

static bs_time_t Timer_COMP = TIME_NEVER; /* Time when the READY event will be generated */

static enum {
  COMP_IDLE = 0, /* Stopped */
  COMP_STARTING, /* START triggered, waiting for READY */
  COMP_RUNNING   /* READY was generated, the comparator output is valid */
} comp_state;

static bool comp_out; /* Comparator output (true = ABOVE, VIN+ > VIN-). Valid when running */

/* The interrupt enable mask is kept in NRF_COMP_regs.INTEN */

static void nhw_comp_init(void) {
  memset(&NRF_COMP_regs, 0, sizeof(NRF_COMP_regs));
  comp_state = COMP_IDLE;
  comp_out = false;
  Timer_COMP = TIME_NEVER;
}

NSI_TASK(nhw_comp_init, HW_INIT, 100);

bool nhw_COMP_is_enabled(void) {
  return (NRF_COMP_regs.ENABLE & COMP_ENABLE_ENABLE_Msk) == COMP_ENABLE_ENABLE_Enabled;
}

static bool comp_is_diff_mode(void) {
  return ((NRF_COMP_regs.MODE & COMP_MODE_MAIN_Msk) >> COMP_MODE_MAIN_Pos) == COMP_MODE_MAIN_Diff;
}

static uint32_t comp_refsel(void) {
  return (NRF_COMP_regs.REFSEL & COMP_REFSEL_REFSEL_Msk) >> COMP_REFSEL_REFSEL_Pos;
}

static bool comp_uses_internal_ref(void) {
  uint32_t refsel = comp_refsel();

  return !comp_is_diff_mode() &&
         ((refsel == COMP_REFSEL_REFSEL_Int1V2) || (refsel == COMP_REFSEL_REFSEL_Int1V8) ||
          (refsel == COMP_REFSEL_REFSEL_Int2V4));
}

/* The analog input selected by EXTREFSEL (VIN- in differential mode, AREF in single-ended) */
static double comp_extref(void) {
  return nhw_ain_get_voltage((NRF_COMP_regs.EXTREFSEL & COMP_EXTREFSEL_EXTREFSEL_Msk)
                             >> COMP_EXTREFSEL_EXTREFSEL_Pos);
}

/* VREF, for single-ended mode */
static double comp_vref(void) {
  uint32_t refsel = comp_refsel();

  switch (refsel) {
  case COMP_REFSEL_REFSEL_Int1V2:
    return 1.2;
  case COMP_REFSEL_REFSEL_Int1V8:
    return 1.8;
  case COMP_REFSEL_REFSEL_Int2V4:
    return 2.4;
  case COMP_REFSEL_REFSEL_VDD:
    return nhw_ain_get_vdd();
  case COMP_REFSEL_REFSEL_ARef:
    return comp_extref();
  default:
    bs_trace_error_time_line("COMP: REFSEL = %u is a reserved value\n", refsel);
    return 0; /* Unreachable */
  }
}

/*
 * Evaluate the comparator output.
 * In single-ended mode the threshold depends on the current output (VUP or VDOWN).
 * In differential mode with <use_hyst> (and HYST enabled), it also does.
 */
static bool comp_compare(bool use_hyst) {
  double vin_p = nhw_ain_get_voltage((NRF_COMP_regs.PSEL & COMP_PSEL_PSEL_Msk)
                                     >> COMP_PSEL_PSEL_Pos);

  if (comp_is_diff_mode()) {
    double vin_m = comp_extref();

    if (use_hyst && (NRF_COMP_regs.HYST & COMP_HYST_HYST_Msk)) {
      if (comp_out) {
        return vin_p > vin_m - NHW_COMP_V_DIFFHYST / 2;
      } else {
        return vin_p > vin_m + NHW_COMP_V_DIFFHYST / 2;
      }
    }
    return vin_p > vin_m;
  } else {
    uint32_t th;
    double vref = comp_vref();

    if (comp_out) {
      th = (NRF_COMP_regs.TH & COMP_TH_THDOWN_Msk) >> COMP_TH_THDOWN_Pos;
    } else {
      th = (NRF_COMP_regs.TH & COMP_TH_THUP_Msk) >> COMP_TH_THUP_Pos;
    }
    return vin_p > (th + 1) * vref / 64.0;
  }
}

/* Warn about configurations the spec does not allow */
static void comp_check_config(void) {
  if (comp_is_diff_mode()) {
    return;
  }
  if (comp_refsel() != COMP_REFSEL_REFSEL_VDD) {
    double vref = comp_vref();
    double vdd = nhw_ain_get_vdd();

    if (vref > vdd - 0.3) {
      bs_trace_warning_time_line("COMP: VREF (%.3fV) must be at least 0.3V below VDD (%.3fV)\n",
                                 vref, vdd);
    }
  }
}

static void nhw_COMP_eval_interrupt(uint inst) {
  static bool comp_int_line[NHW_COMP_TOTAL_INST]; /* Is the COMP currently driving its interrupt line high */
  /* Mapping of peripheral instance to {int controller instance, int number} */
  static struct nhw_irq_mapping nhw_comp_irq_map[NHW_COMP_TOTAL_INST] = NHW_COMP_INT_MAP;
  bool new_int_line = false;

  NHW_CHECK_INTERRUPT_si(COMP, READY, NRF_COMP_regs.INTEN)
  NHW_CHECK_INTERRUPT_si(COMP, DOWN, NRF_COMP_regs.INTEN)
  NHW_CHECK_INTERRUPT_si(COMP, UP, NRF_COMP_regs.INTEN)
  NHW_CHECK_INTERRUPT_si(COMP, CROSS, NRF_COMP_regs.INTEN)

  hw_irq_ctrl_toggle_level_irq_line_if(&comp_int_line[inst],
                                       new_int_line,
                                       &nhw_comp_irq_map[inst]);
}

static NHW_SIGNAL_EVENT_ns_si(COMP, READY)
static NHW_SIGNAL_EVENT_ns_si(COMP, DOWN)
static NHW_SIGNAL_EVENT_ns_si(COMP, UP)
static NHW_SIGNAL_EVENT_ns_si(COMP, CROSS)

void nhw_COMP_TASK_START(void) {
  if (!nhw_COMP_is_enabled()) {
    bs_trace_warning_time_line("COMP: START triggered while the peripheral is disabled, "
                               "ignored\n");
    return;
  }
  if (comp_state != COMP_IDLE) {
    return;
  }
#if defined(NHW_LPCOMP_TOTAL_INST)
  if (nhw_LPCOMP_is_enabled()) {
    bs_trace_warning_time_line("COMP: START triggered while the LPCOMP is enabled. In real HW "
                               "they share the same registers, and only one can be used at "
                               "a time\n");
  }
#endif
  comp_state = COMP_STARTING;
  if (comp_uses_internal_ref()) {
    Timer_COMP = nsi_hws_get_time() + NHW_COMP_t_INT_REF_START;
  } else {
    Timer_COMP = nsi_hws_get_time() + NHW_COMP_t_COMP_START;
  }
  nsi_hws_find_next_event();
}

void nhw_COMP_TASK_STOP(void) {
  comp_state = COMP_IDLE;
  if (Timer_COMP != TIME_NEVER) {
    Timer_COMP = TIME_NEVER;
    nsi_hws_find_next_event();
  }
}

void nhw_COMP_TASK_SAMPLE(void) {
  if (comp_state != COMP_RUNNING) {
    /* The output is not valid before READY: RESULT is not updated */
    return;
  }
  NRF_COMP_regs.RESULT = comp_out ? COMP_RESULT_RESULT_Above : COMP_RESULT_RESULT_Below;
}

/* The startup time has elapsed */
static void nhw_comp_timer_triggered(void) {
  Timer_COMP = TIME_NEVER;
  nsi_hws_find_next_event();

  comp_check_config();

  comp_state = COMP_RUNNING;
  comp_out = false; /* In single-ended mode, the first threshold is VUP */
  comp_out = comp_compare(false);

  nhw_COMP_signal_EVENTS_READY_noshort(0);
  /* SAMPLE before STOP, so that READY_SAMPLE + READY_STOP still samples */
  NHW_SHORT_si(COMP, READY, SAMPLE)
  NHW_SHORT_si(COMP, READY, STOP)
}

NSI_HW_EVENT(Timer_COMP, nhw_comp_timer_triggered, 50);

void nhw_COMP_analog_input_changed(void) {
  if (comp_state != COMP_RUNNING) {
    return;
  }

  bool new_out = comp_compare(true);

  if (new_out == comp_out) {
    return;
  }
  comp_out = new_out;

  /* UP or DOWN, and CROSS, are generated together: signal all events before any short */
  if (new_out) {
    nhw_COMP_signal_EVENTS_UP_noshort(0);
  } else {
    nhw_COMP_signal_EVENTS_DOWN_noshort(0);
  }
  nhw_COMP_signal_EVENTS_CROSS_noshort(0);

  if (new_out) {
    NHW_SHORT_si(COMP, UP, STOP)
  } else {
    NHW_SHORT_si(COMP, DOWN, STOP)
  }
  NHW_SHORT_si(COMP, CROSS, STOP)
}

void nhw_COMP_regw_sideeffects_ENABLE(void) {
  if (!nhw_COMP_is_enabled() && (comp_state != COMP_IDLE)) {
    bs_trace_warning_time_line("COMP: Disabled while running, it should be stopped first\n");
    nhw_COMP_TASK_STOP();
  }
}

NHW_SIDEEFFECTS_INTEN(COMP, NRF_COMP_regs., NRF_COMP_regs.INTEN)
NHW_SIDEEFFECTS_INTSET_si(COMP, NRF_COMP_regs., NRF_COMP_regs.INTEN)
NHW_SIDEEFFECTS_INTCLR_si(COMP, NRF_COMP_regs., NRF_COMP_regs.INTEN)

NHW_SIDEEFFECTS_EVENTS(COMP)

NHW_SIDEEFFECTS_TASKS_si(COMP, START)
NHW_SIDEEFFECTS_TASKS_si(COMP, STOP)
NHW_SIDEEFFECTS_TASKS_si(COMP, SAMPLE)
