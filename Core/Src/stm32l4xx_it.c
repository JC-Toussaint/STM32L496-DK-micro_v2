/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    stm32l4xx_it.c
  * @brief   Interrupt Service Routines.
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "stm32l4xx_it.h"
/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "stm32l496g_discovery_audio.h"
#include "stm32l496g_discovery_sram.h"
/* USER CODE END Includes */

/******************************************************************************/
/*           Cortex-M4 Processor Interruption and Exception Handlers          */
/******************************************************************************/
/**
  * @brief This function handles Non maskable interrupt.
  */
void NMI_Handler(void)
{
  while (1)
  {
  }
}

/**
  * @brief This function handles Hard fault interrupt.
  */
void HardFault_Handler(void)
{
  /* USER CODE BEGIN HardFault_IRQn 0 */
  /* Diagnostic : en debug, lire ces variables (ou Window > Show View > Fault Analyzer) */
  volatile uint32_t hfsr = SCB->HFSR;
  volatile uint32_t cfsr = SCB->CFSR;
  volatile uint32_t bfar = SCB->BFAR;
  (void)hfsr;
  (void)cfsr;
  (void)bfar;
  /* USER CODE END HardFault_IRQn 0 */
  while (1)
  {
  }
}

/**
  * @brief This function handles Memory management fault.
  */
void MemManage_Handler(void)
{
  while (1)
  {
  }
}

/**
  * @brief This function handles Prefetch fault, memory access fault.
  */
void BusFault_Handler(void)
{
  while (1)
  {
  }
}

/**
  * @brief This function handles Undefined instruction or illegal state.
  */
void UsageFault_Handler(void)
{
  while (1)
  {
  }
}

/**
  * @brief This function handles System service call via SWI instruction.
  */
void SVC_Handler(void)
{
}

/**
  * @brief This function handles Debug monitor.
  */
void DebugMon_Handler(void)
{
}

/**
  * @brief This function handles Pendable request for system service.
  */
void PendSV_Handler(void)
{
}

/**
  * @brief This function handles System tick timer.
  */
void SysTick_Handler(void)
{
  HAL_IncTick();
}

/******************************************************************************/
/* STM32L4xx Peripheral Interrupt Handlers                                    */
/******************************************************************************/

/* USER CODE BEGIN 1 */
/**
  * @brief DMA du filtre DFSDM0 (micro gauche M1). Le BSP audio configure le
  *        canal DMA et active l'IT, mais ne fournit pas le handler.
  */
void DMA1_Channel4_IRQHandler(void)
{
  HAL_DMA_IRQHandler(BSP_AUDIO_hDfsdmLeftFilter.hdmaReg);
}

/**
  * @brief DMA du filtre DFSDM1 (micro droit M2).
  */
void DMA1_Channel5_IRQHandler(void)
{
  HAL_DMA_IRQHandler(BSP_AUDIO_hDfsdmRightFilter.hdmaReg);
}

/**
  * @brief DMA memoire -> memoire de la PSRAM. BSP_SRAM_Init() configure ce canal
  *        et active son IT ; l'application copie en PSRAM par le CPU, mais le
  *        handler est la au cas ou BSP_SRAM_ReadData_DMA/WriteData_DMA serait utilise.
  */
void DMA1_Channel1_IRQHandler(void)
{
  BSP_SRAM_DMA_IRQHandler();
}
/* USER CODE END 1 */
