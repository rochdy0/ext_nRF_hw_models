/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Note that the function prototypes are taken from the NRFx HAL
 */
#include "hal/nrf_comp.h"
#include "bs_tracing.h"
#include "NHW_COMP.h"

extern NRF_COMP_Type NRF_COMP_regs;

void nrf_comp_task_trigger(NRF_COMP_Type * p_reg, nrf_comp_task_t task)
{
  *((volatile uint32_t *)((uint8_t *)p_reg + (uint32_t)task)) = 0x1UL;

  if (task == NRF_COMP_TASK_START) {
    nhw_COMP_regw_sideeffects_TASKS_START();
  } else if (task == NRF_COMP_TASK_STOP) {
    nhw_COMP_regw_sideeffects_TASKS_STOP();
  } else if (task == NRF_COMP_TASK_SAMPLE) {
    nhw_COMP_regw_sideeffects_TASKS_SAMPLE();
  } else {
    bs_trace_error_line_time("Not supported task started in %s\n", __func__);
  }
}

void nrf_comp_event_clear(NRF_COMP_Type * p_reg, nrf_comp_event_t event)
{
  *((volatile uint32_t *)((uint8_t *)p_reg + (uint32_t)event)) = 0x0UL;
  nhw_COMP_regw_sideeffects_EVENTS_all(0);
}

void nrf_comp_int_enable(NRF_COMP_Type * p_reg, uint32_t mask)
{
  (void) p_reg;
  NRF_COMP_regs.INTENSET = mask;
  nhw_COMP_regw_sideeffects_INTENSET();
}

void nrf_comp_int_disable(NRF_COMP_Type * p_reg, uint32_t mask)
{
  (void) p_reg;
  NRF_COMP_regs.INTENCLR = mask;
  nhw_COMP_regw_sideeffects_INTENCLR();
}

void nrf_comp_enable(NRF_COMP_Type * p_reg)
{
  p_reg->ENABLE = COMP_ENABLE_ENABLE_Enabled << COMP_ENABLE_ENABLE_Pos;
  nhw_COMP_regw_sideeffects_ENABLE();
}

void nrf_comp_disable(NRF_COMP_Type * p_reg)
{
  p_reg->ENABLE = COMP_ENABLE_ENABLE_Disabled << COMP_ENABLE_ENABLE_Pos;
  nhw_COMP_regw_sideeffects_ENABLE();
}
