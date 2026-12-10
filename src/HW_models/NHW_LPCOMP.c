/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * LPCOMP - Low-power comparator
 * https://docs.nordicsemi.com/bundle/ps_nrf52833/page/lpcomp.html
 *
 * Compares the voltage of an analog input (VIN+, selected by PSEL) against a reference
 * (VIN-, a fraction of VDD or AIN0/AIN1, selected by REFSEL and EXTREFSEL).
 * The voltages are read from the AIN model (NHW_AIN.c), which tests set through the cheat
 * interface. The AIN model notifies this model each time one of those voltages changes.
 *
 * Notes:
 *  * The startup time (START -> READY) is modeled as NHW_LPCOMP_t_STARTUP.
 *  * The comparator output is evaluated when READY is generated (no UP/DOWN/CROSS event is
 *    generated for the initial state), and then each time an input voltage changes.
 *    UP/DOWN/CROSS are generated instantaneously, at the time the voltage changes
 *    (the ~5us propagation delay of the real HW is not modeled).
 *  * When HYST is enabled, the upward crossing level is VIN- + NHW_LPCOMP_V_HYST/2, and the
 *    downward one is VIN- - NHW_LPCOMP_V_HYST/2. Without hysteresis, VIN+ > VIN- gives 1.
 *  * The input offset and reference ladder errors are not modeled.
 *  * Changing PSEL, REFSEL, EXTREFSEL or HYST while the comparator is running is not allowed
 *    by the spec. The model does not check it, and will just take the new configuration
 *    into account the next time it evaluates the comparator.
 *  * Disabling the peripheral (ENABLE = 0) stops it, without generating any event.
 *  * System OFF and the ANADETECT signal are not modeled: the LPCOMP cannot wake up the
 *    device, and the ANADETECT register has no effect.
 *  * In real HW the LPCOMP and COMP share the same registers (and peripheral ID), and only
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
#include "NHW_LPCOMP.h"
#include "NHW_AIN.h"
#include "NHW_peri_types.h"
#include "NHW_xPPI.h"
#include "irq_ctrl.h"
#if defined(NHW_COMP_TOTAL_INST)
#include "NHW_COMP.h"
#endif

#if NHW_LPCOMP_TOTAL_INST > 1
#error "This model only supports 1 instance so far"
#endif
#if NHW_HAS_DPPI
#error "This model does not support DPPI yet"
#endif

NRF_LPCOMP_Type NRF_LPCOMP_regs;

static bs_time_t Timer_LPCOMP = TIME_NEVER; /* Time when the READY event will be generated */

static enum {
  LPCOMP_IDLE = 0, /* Stopped */
  LPCOMP_STARTING, /* START triggered, waiting for READY */
  LPCOMP_RUNNING   /* READY was generated, the comparator output is valid */
} lpcomp_state;

static bool lpcomp_out; /* Comparator output (true = VIN+ above VIN-). Valid when running */
static uint32_t LPCOMP_INTEN; /* Interrupt enable */

static void nhw_lpcomp_init(void) {
  memset(&NRF_LPCOMP_regs, 0, sizeof(NRF_LPCOMP_regs));
  lpcomp_state = LPCOMP_IDLE;
  lpcomp_out = false;
  LPCOMP_INTEN = 0;
  Timer_LPCOMP = TIME_NEVER;
}

NSI_TASK(nhw_lpcomp_init, HW_INIT, 100);

bool nhw_LPCOMP_is_enabled(void) {
  return (NRF_LPCOMP_regs.ENABLE & LPCOMP_ENABLE_ENABLE_Msk) == LPCOMP_ENABLE_ENABLE_Enabled;
}

/* VIN+: the voltage of the analog input selected by PSEL */
static double lpcomp_vin_plus(void) {
  return nhw_ain_get_voltage(NRF_LPCOMP_regs.PSEL & LPCOMP_PSEL_PSEL_Msk);
}

/* VIN-: the reference selected by REFSEL (and EXTREFSEL) */
static double lpcomp_vin_minus(void) {
  uint32_t refsel = NRF_LPCOMP_regs.REFSEL & LPCOMP_REFSEL_REFSEL_Msk;

  if (refsel == LPCOMP_REFSEL_REFSEL_ARef) {
    /* EXTREFSEL: 0 => AIN0, 1 => AIN1 */
    return nhw_ain_get_voltage(NRF_LPCOMP_regs.EXTREFSEL & LPCOMP_EXTREFSEL_EXTREFSEL_Msk);
  } else if (refsel <= LPCOMP_REFSEL_REFSEL_Ref7_8Vdd) {
    /* 0..6 => VDD * 1/8 .. 7/8 */
    return nhw_ain_get_vdd() * (refsel + 1) / 8.0;
  } else {
    /* 8..15 => VDD * 1/16, 3/16, .. 15/16 */
    return nhw_ain_get_vdd() * (2 * (refsel - LPCOMP_REFSEL_REFSEL_Ref1_16Vdd) + 1) / 16.0;
  }
}

/*
 * Evaluate the comparator output.
 * With <use_hyst> (and HYST enabled), the threshold depends on the current output
 */
static bool lpcomp_compare(bool use_hyst) {
  double vin_p = lpcomp_vin_plus();
  double vin_m = lpcomp_vin_minus();

  if (use_hyst && (NRF_LPCOMP_regs.HYST & LPCOMP_HYST_HYST_Msk)) {
    if (lpcomp_out) {
      return vin_p > vin_m - NHW_LPCOMP_V_HYST / 2;
    } else {
      return vin_p > vin_m + NHW_LPCOMP_V_HYST / 2;
    }
  }
  return vin_p > vin_m;
}

static void nhw_LPCOMP_eval_interrupt(uint inst) {
  static bool lpcomp_int_line[NHW_LPCOMP_TOTAL_INST]; /* Is the LPCOMP currently driving its interrupt line high */
  /* Mapping of peripheral instance to {int controller instance, int number} */
  static struct nhw_irq_mapping nhw_lpcomp_irq_map[NHW_LPCOMP_TOTAL_INST] = NHW_LPCOMP_INT_MAP;
  bool new_int_line = false;

  NHW_CHECK_INTERRUPT_si(LPCOMP, READY, LPCOMP_INTEN)
  NHW_CHECK_INTERRUPT_si(LPCOMP, DOWN, LPCOMP_INTEN)
  NHW_CHECK_INTERRUPT_si(LPCOMP, UP, LPCOMP_INTEN)
  NHW_CHECK_INTERRUPT_si(LPCOMP, CROSS, LPCOMP_INTEN)

  hw_irq_ctrl_toggle_level_irq_line_if(&lpcomp_int_line[inst],
                                       new_int_line,
                                       &nhw_lpcomp_irq_map[inst]);
}

static NHW_SIGNAL_EVENT_ns_si(LPCOMP, READY)
static NHW_SIGNAL_EVENT_ns_si(LPCOMP, DOWN)
static NHW_SIGNAL_EVENT_ns_si(LPCOMP, UP)
static NHW_SIGNAL_EVENT_ns_si(LPCOMP, CROSS)

void nhw_LPCOMP_TASK_START(void) {
  if (!nhw_LPCOMP_is_enabled()) {
    bs_trace_warning_time_line("LPCOMP: START triggered while the peripheral is disabled, "
                               "ignored\n");
    return;
  }
  if (lpcomp_state != LPCOMP_IDLE) {
    return;
  }
#if defined(NHW_COMP_TOTAL_INST)
  if (nhw_COMP_is_enabled()) {
    bs_trace_warning_time_line("LPCOMP: START triggered while the COMP is enabled. In real HW "
                               "they share the same registers, and only one can be used at "
                               "a time\n");
  }
#endif
  lpcomp_state = LPCOMP_STARTING;
  Timer_LPCOMP = nsi_hws_get_time() + NHW_LPCOMP_t_STARTUP;
  nsi_hws_find_next_event();
}

void nhw_LPCOMP_TASK_STOP(void) {
  lpcomp_state = LPCOMP_IDLE;
  if (Timer_LPCOMP != TIME_NEVER) {
    Timer_LPCOMP = TIME_NEVER;
    nsi_hws_find_next_event();
  }
}

void nhw_LPCOMP_TASK_SAMPLE(void) {
  if (lpcomp_state != LPCOMP_RUNNING) {
    /* The output is not valid before READY: RESULT is not updated */
    return;
  }
  NRF_LPCOMP_regs.RESULT = lpcomp_out ? LPCOMP_RESULT_RESULT_Above : LPCOMP_RESULT_RESULT_Below;
}

/* The startup time has elapsed */
static void nhw_lpcomp_timer_triggered(void) {
  Timer_LPCOMP = TIME_NEVER;
  nsi_hws_find_next_event();

  lpcomp_state = LPCOMP_RUNNING;
  lpcomp_out = lpcomp_compare(false);

  nhw_LPCOMP_signal_EVENTS_READY_noshort(0);
  /* SAMPLE before STOP, so that READY_SAMPLE + READY_STOP still samples */
  NHW_SHORT_si(LPCOMP, READY, SAMPLE)
  NHW_SHORT_si(LPCOMP, READY, STOP)
}

NSI_HW_EVENT(Timer_LPCOMP, nhw_lpcomp_timer_triggered, 50);

void nhw_LPCOMP_analog_input_changed(void) {
  if (lpcomp_state != LPCOMP_RUNNING) {
    return;
  }

  bool new_out = lpcomp_compare(true);

  if (new_out == lpcomp_out) {
    return;
  }
  lpcomp_out = new_out;

  /* UP or DOWN, and CROSS, are generated together: signal all events before any short */
  if (new_out) {
    nhw_LPCOMP_signal_EVENTS_UP_noshort(0);
  } else {
    nhw_LPCOMP_signal_EVENTS_DOWN_noshort(0);
  }
  nhw_LPCOMP_signal_EVENTS_CROSS_noshort(0);

  if (new_out) {
    NHW_SHORT_si(LPCOMP, UP, STOP)
  } else {
    NHW_SHORT_si(LPCOMP, DOWN, STOP)
  }
  NHW_SHORT_si(LPCOMP, CROSS, STOP)
}

void nhw_LPCOMP_regw_sideeffects_ENABLE(void) {
  if (!nhw_LPCOMP_is_enabled()) {
    nhw_LPCOMP_TASK_STOP();
  }
}

NHW_SIDEEFFECTS_INTSET_si(LPCOMP, NRF_LPCOMP_regs., LPCOMP_INTEN)
NHW_SIDEEFFECTS_INTCLR_si(LPCOMP, NRF_LPCOMP_regs., LPCOMP_INTEN)

NHW_SIDEEFFECTS_EVENTS(LPCOMP)

NHW_SIDEEFFECTS_TASKS_si(LPCOMP, START)
NHW_SIDEEFFECTS_TASKS_si(LPCOMP, STOP)
NHW_SIDEEFFECTS_TASKS_si(LPCOMP, SAMPLE)
