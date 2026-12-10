/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef _NRF_HW_MODEL_SAADC_H
#define _NRF_HW_MODEL_SAADC_H

#ifdef __cplusplus
extern "C"{
#endif

void nhw_SAADC_regw_sideeffects_TASKS_START(void);
void nhw_SAADC_regw_sideeffects_TASKS_SAMPLE(void);
void nhw_SAADC_regw_sideeffects_TASKS_STOP(void);
void nhw_SAADC_regw_sideeffects_TASKS_CALIBRATEOFFSET(void);
void nhw_SAADC_regw_sideeffects_INTEN(unsigned int inst);
void nhw_SAADC_regw_sideeffects_INTENSET(void);
void nhw_SAADC_regw_sideeffects_INTENCLR(void);
void nhw_SAADC_regw_sideeffects_ENABLE(void);
void nhw_SAADC_regw_sideeffects_EVENTS_all(unsigned int inst);
void nhw_SAADC_TASK_START(void);
void nhw_SAADC_TASK_SAMPLE(void);
void nhw_SAADC_TASK_STOP(void);
void nhw_SAADC_TASK_CALIBRATEOFFSET(void);

#ifdef __cplusplus
}
#endif

#endif /* _NRF_HW_MODEL_SAADC_H */
