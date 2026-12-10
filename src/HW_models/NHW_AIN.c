/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * AIN - Analog inputs
 *
 * Holds the voltages applied to the analog inputs (AIN0..NHW_AIN_NBR-1) and to the supply
 * rails (VDD, and VDDH where the SOC has it), so the analog peripherals models
 * (SAADC, COMP, LPCOMP) can read them.
 * This is not a peripheral: it has no registers. Tests set these voltages through the
 * cheat interface (hw_testcheat_if.h).
 *
 * Notes:
 *  * Out of boot the AINs are at 0V, and VDD and VDDH at NHW_AIN_VDD_DEFAULT.
 *    Each voltage keeps its value until a test changes it.
 *  * These voltages are external stimuli: a SOC reset does not change them.
 *  * The analog and digital sides of a pin are independent: an AIN voltage does not change
 *    the level the GPIO model sees on that pin, and driving that pin as a GPIO output does
 *    not change the AIN voltage.
 *  * The source impedance and noise are not modeled.
 */

#include "bs_tracing.h"
#include "NHW_config.h"
#include "NHW_AIN.h"
#if defined(NHW_LPCOMP_TOTAL_INST)
#include "NHW_LPCOMP.h"
#endif
#if defined(NHW_COMP_TOTAL_INST)
#include "NHW_COMP.h"
#endif

#ifndef NHW_AIN_NBR
#error "This SOC variant does not define its analog inputs (NHW_AIN_NBR)"
#endif

static double ain_voltage[NHW_AIN_NBR];
static double vdd = NHW_AIN_VDD_DEFAULT;
#if NHW_AIN_HAS_VDDH
static double vddh = NHW_AIN_VDD_DEFAULT;
#endif

/*
 * Let the analog peripherals models know that a voltage they may be using changed,
 * so they can react right away (e.g. a comparator generating a crossing event)
 */
static void nhw_ain_notify_change(void) {
#if defined(NHW_LPCOMP_TOTAL_INST)
  nhw_LPCOMP_analog_input_changed();
#endif
#if defined(NHW_COMP_TOTAL_INST)
  nhw_COMP_analog_input_changed();
#endif
}

static void nhw_ain_check_index(unsigned int ain, const char *func) {
  if (ain >= NHW_AIN_NBR) {
    bs_trace_error_time_line("%s: AIN%u does not exist (this SOC has %u analog inputs)\n",
                             func, ain, NHW_AIN_NBR);
  }
}

double nhw_ain_get_voltage(unsigned int ain) {
  nhw_ain_check_index(ain, __func__);
  return ain_voltage[ain];
}

double nhw_ain_get_vdd(void) {
  return vdd;
}

#if NHW_AIN_HAS_VDDH
double nhw_ain_get_vddh(void) {
  return vddh;
}
#endif

/*
 * Cheat interface to set the voltage applied to AIN<ain>.
 */
void hw_ain_cheat_set_voltage(unsigned int ain, double volts) {
  nhw_ain_check_index(ain, __func__);
  if (volts < -0.3 || volts > vdd + 0.3) {
    bs_trace_warning_time_line("%s: AIN%u set to %.3fV, outside of the absolute maximum "
                               "ratings (-0.3V..VDD+0.3V, VDD=%.3fV). "
                               "Note voltages are given in V, not mV\n",
                               __func__, ain, volts, vdd);
  }
  ain_voltage[ain] = volts;
  nhw_ain_notify_change();
}

/* Cheat interface to read back the voltage applied to AIN<ain> */
double hw_ain_cheat_get_voltage(unsigned int ain) {
  return nhw_ain_get_voltage(ain);
}

/* Cheat interface to set / get the VDD supply voltage */
void hw_vdd_cheat_set_voltage(double volts) {
  vdd = volts;
  nhw_ain_notify_change();
}

double hw_vdd_cheat_get_voltage(void) {
  return vdd;
}

#if NHW_AIN_HAS_VDDH
/* Cheat interface to set / get the VDDH supply voltage */
void hw_vddh_cheat_set_voltage(double volts) {
  vddh = volts;
}

double hw_vddh_cheat_get_voltage(void) {
  return vddh;
}
#endif
