/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Note that the function prototypes are taken from the NRFx HAL
 */
#include "hal/nrf_lpcomp.h"
#include "bs_tracing.h"
#include "NHW_LPCOMP.h"

extern NRF_LPCOMP_Type NRF_LPCOMP_regs;

void nrf_lpcomp_task_trigger(NRF_LPCOMP_Type * p_reg, nrf_lpcomp_task_t task)
{
  *((volatile uint32_t *)((uint8_t *)p_reg + (uint32_t)task)) = 0x1UL;

  if (task == NRF_LPCOMP_TASK_START) {
    nhw_LPCOMP_regw_sideeffects_TASKS_START();
  } else if (task == NRF_LPCOMP_TASK_STOP) {
    nhw_LPCOMP_regw_sideeffects_TASKS_STOP();
  } else if (task == NRF_LPCOMP_TASK_SAMPLE) {
    nhw_LPCOMP_regw_sideeffects_TASKS_SAMPLE();
  } else {
    bs_trace_error_line_time("Not supported task started in %s\n", __func__);
  }
}

void nrf_lpcomp_event_clear(NRF_LPCOMP_Type * p_reg, nrf_lpcomp_event_t event)
{
  *((volatile uint32_t *)((uint8_t *)p_reg + (uint32_t)event)) = 0x0UL;
  nhw_LPCOMP_regw_sideeffects_EVENTS_all(0);
}

void nrf_lpcomp_int_enable(NRF_LPCOMP_Type * p_reg, uint32_t mask)
{
  (void) p_reg;
  NRF_LPCOMP_regs.INTENSET = mask;
  nhw_LPCOMP_regw_sideeffects_INTENSET();
}

void nrf_lpcomp_int_disable(NRF_LPCOMP_Type * p_reg, uint32_t mask)
{
  (void) p_reg;
  NRF_LPCOMP_regs.INTENCLR = mask;
  nhw_LPCOMP_regw_sideeffects_INTENCLR();
}

void nrf_lpcomp_enable(NRF_LPCOMP_Type * p_reg)
{
  p_reg->ENABLE = LPCOMP_ENABLE_ENABLE_Enabled << LPCOMP_ENABLE_ENABLE_Pos;
  nhw_LPCOMP_regw_sideeffects_ENABLE();
}

void nrf_lpcomp_disable(NRF_LPCOMP_Type * p_reg)
{
  p_reg->ENABLE = LPCOMP_ENABLE_ENABLE_Disabled << LPCOMP_ENABLE_ENABLE_Pos;
  nhw_LPCOMP_regw_sideeffects_ENABLE();
}
