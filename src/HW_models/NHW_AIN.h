/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _NRF_HW_MODEL_AIN_H
#define _NRF_HW_MODEL_AIN_H

#ifdef __cplusplus
extern "C"{
#endif

/*
 * Interface for the analog peripherals models (SAADC, COMP, LPCOMP)
 * to read the voltages (in V) at their inputs.
 * Tests set these voltages through hw_testcheat_if.h.
 * nhw_ain_get_vddh() is only available in SOCs which have a VDDH supply pin.
 */
double nhw_ain_get_voltage(unsigned int ain);
double nhw_ain_get_vdd(void);
double nhw_ain_get_vddh(void);

#ifdef __cplusplus
}
#endif

#endif /* _NRF_HW_MODEL_AIN_H */
