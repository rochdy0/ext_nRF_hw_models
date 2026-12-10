/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef _NRF_HW_MODEL_COMP_H
#define _NRF_HW_MODEL_COMP_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

void nhw_COMP_regw_sideeffects_TASKS_START(void);
void nhw_COMP_regw_sideeffects_TASKS_STOP(void);
void nhw_COMP_regw_sideeffects_TASKS_SAMPLE(void);
void nhw_COMP_regw_sideeffects_INTEN(unsigned int inst);
void nhw_COMP_regw_sideeffects_INTENSET(void);
void nhw_COMP_regw_sideeffects_INTENCLR(void);
void nhw_COMP_regw_sideeffects_ENABLE(void);
void nhw_COMP_regw_sideeffects_EVENTS_all(unsigned int inst);
void nhw_COMP_TASK_START(void);
void nhw_COMP_TASK_STOP(void);
void nhw_COMP_TASK_SAMPLE(void);

/*
 * To be called by the AIN model when a voltage the COMP may be comparing changes
 * (an AIN or VDD)
 */
void nhw_COMP_analog_input_changed(void);

/* Is the COMP enabled (ENABLE register) */
bool nhw_COMP_is_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* _NRF_HW_MODEL_COMP_H */
