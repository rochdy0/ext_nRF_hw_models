/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Note that the function prototypes are taken from the NRFx HAL
 */
#include "hal/nrf_saadc.h"
#include "bs_tracing.h"
#include "NHW_SAADC.h"

extern NRF_SAADC_Type NRF_SAADC_regs;

void nrf_saadc_task_trigger(NRF_SAADC_Type * p_reg, nrf_saadc_task_t task)
{
  *((volatile uint32_t *)((uint8_t *)p_reg + (uint32_t)task)) = 0x1UL;

  if (task == NRF_SAADC_TASK_START) {
    nhw_SAADC_regw_sideeffects_TASKS_START();
  } else if (task == NRF_SAADC_TASK_SAMPLE) {
    nhw_SAADC_regw_sideeffects_TASKS_SAMPLE();
  } else if (task == NRF_SAADC_TASK_STOP) {
    nhw_SAADC_regw_sideeffects_TASKS_STOP();
  } else if (task == NRF_SAADC_TASK_CALIBRATEOFFSET) {
    nhw_SAADC_regw_sideeffects_TASKS_CALIBRATEOFFSET();
  } else {
    bs_trace_error_line_time("Not supported task started in %s\n", __func__);
  }
}

void nrf_saadc_event_clear(NRF_SAADC_Type * p_reg, nrf_saadc_event_t event)
{
  *((volatile uint32_t *)((uint8_t *)p_reg + (uint32_t)event)) = 0x0UL;
  nhw_SAADC_regw_sideeffects_EVENTS_all(0);
}

void nrf_saadc_int_set(NRF_SAADC_Type * p_reg, uint32_t mask)
{
  (void) p_reg;
  NRF_SAADC_regs.INTEN = mask;
  nhw_SAADC_regw_sideeffects_INTEN(0);
}

void nrf_saadc_int_enable(NRF_SAADC_Type * p_reg, uint32_t mask)
{
  (void) p_reg;
  NRF_SAADC_regs.INTENSET = mask;
  nhw_SAADC_regw_sideeffects_INTENSET();
}

void nrf_saadc_int_disable(NRF_SAADC_Type * p_reg, uint32_t mask)
{
  (void) p_reg;
  NRF_SAADC_regs.INTENCLR = mask;
  nhw_SAADC_regw_sideeffects_INTENCLR();
}

void nrf_saadc_enable(NRF_SAADC_Type * p_reg)
{
  p_reg->ENABLE = SAADC_ENABLE_ENABLE_Enabled << SAADC_ENABLE_ENABLE_Pos;
  nhw_SAADC_regw_sideeffects_ENABLE();
}

void nrf_saadc_disable(NRF_SAADC_Type * p_reg)
{
  p_reg->ENABLE = SAADC_ENABLE_ENABLE_Disabled << SAADC_ENABLE_ENABLE_Pos;
  nhw_SAADC_regw_sideeffects_ENABLE();
}
