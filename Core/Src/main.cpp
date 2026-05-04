/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.cpp
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "usb_host.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

//#include <bit>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <cstring>

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define X_START   (-500.0f)
#define X_END     ( 500.0f)
#define X_STEP    ( 1.0f)
#define REPEAT    (5)

#define LIMIT_TANH 4.9717f
#define LIMIT_SIGM 9.9435f
#define LIMIT_GELU 3.6f
#define LIMIT_SWISH 8.0f
#define N_X       ((int)(((X_END - X_START) / X_STEP) + 1.0f))
#define N_MEAS    (N_X * REPEAT)
#define PI 3.1415926535f
#define PAD_NOPS(N) __asm volatile (".rept " #N "\n\t nop \n\t .endr" ::: "memory")


__attribute__((aligned(32)))
volatile uint32_t g_cycles[N_MEAS];

__attribute__((aligned(32)))
volatile float g_xvals[N_MEAS];

__attribute__((aligned(32))) volatile float    g_yvals[N_MEAS]; /* useful for sanity */
volatile uint32_t g_idx = 0;
volatile float g_sink = 0.0f;


/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
I2C_HandleTypeDef hi2c1;

I2S_HandleTypeDef hi2s2;
I2S_HandleTypeDef hi2s3;

SPI_HandleTypeDef hspi1;


/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
void PeriphCommonClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_I2C1_Init(void);
static void MX_I2S2_Init(void);
static void MX_I2S3_Init(void);
static void MX_SPI1_Init(void);
void MX_USB_HOST_Process(void);

/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */


__attribute__((noinline))
static float sigmoid(float x) {
    return 1.0f / (1.0f + expf(-x));
}

__attribute__((noinline))
static float relu(float x) {
    return (x > 0.0f) ? x : 0.0f;
}

__attribute__((noinline))
static float tanh_activation(float x) {
    float e = expf(-2.0f * x);
    return (1.0f - e) / (1.0f + e);
}


static inline uint32_t f32_to_u32(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof(u));
    return u;
}

static inline float u32_to_f32(uint32_t u) {
    float x;
    memcpy(&x, &u, sizeof(x));
    return x;
}


static inline void thread_barrier(void) {
    std::atomic_signal_fence(std::memory_order_seq_cst);
}

static inline void measure_barrier(void) {
	thread_barrier();
    __DSB();
    __ISB();
    thread_barrier();
}


static void dwt_init(void) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static inline uint32_t dwt_cycles(void) {
    return DWT->CYCCNT;
}


static inline float ct_select_f32(float a, float b, uint32_t mask) {
    uint32_t ua = f32_to_u32(a);
    uint32_t ub = f32_to_u32(b);
    uint32_t ur = (ua & ~mask) | (ub & mask);
    return u32_to_f32(ur);
}

static inline float ct_fabsf(float x) {
    return u32_to_f32(f32_to_u32(x) & 0x7FFFFFFFu);
}

static inline float ct_copysign1(float x) {
    return std::copysign(1.0f, x);
}

static inline uint32_t ct_mask_abs_gt_limit_tanh(float x) {
    uint32_t ax  = f32_to_u32(x) & 0x7FFFFFFFu;
    uint32_t lim = f32_to_u32(LIMIT_TANH);
    return (uint32_t)(-(int32_t)(ax > lim));
}
static inline uint32_t ct_mask_abs_gt_limit_sigm(float x) {
    uint32_t ax  = f32_to_u32(x) & 0x7FFFFFFFu;
    uint32_t lim = f32_to_u32(LIMIT_SIGM);
    return (uint32_t)(-(int32_t)(ax > lim));
}
static inline uint32_t ct_mask_abs_gt_limit_gelu(float x) {
    uint32_t ax  = f32_to_u32(x) & 0x7FFFFFFFu;
    uint32_t lim = f32_to_u32(LIMIT_GELU);
    return (uint32_t)(-(int32_t)(ax > lim));
}
static inline uint32_t ct_mask_abs_gt_limit_swish(float x) {
    uint32_t ax  = f32_to_u32(x) & 0x7FFFFFFFu;
    uint32_t lim = f32_to_u32(LIMIT_SWISH);
    return (uint32_t)(-(int32_t)(ax > lim));
}


const float p1 = 5.0f / 39.0f;
const float p2 = 2.0f / 715.0f;
const float p3 = 1.0f / 135135.0f;

const float q1 = 6.0f / 13.0f;
const float q2 = 10.0f / 429.0f;
const float q3 = 4.0f / 19305.0f;
const float GELU_CONST =  sqrtf(2/PI);

__attribute__((noinline))
static float core(float x) {
    float t = x * x;

    float p = 1.0f + t * (p1 + t * (p2 + p3 * t));
    float q = 1.0f + t * (q1 + t * (q2 + q3 * t));

    return x * (p / q);
}


__attribute__((noinline))
static float ct_tanh(float x) {

    volatile float r = core(x);

    uint32_t m = ct_mask_abs_gt_limit_tanh(x);  // 0xFFFFFFFF if |x| > LIMIT_F
    float sat  = ct_copysign1(x);          // +1 or -1
    PAD_NOPS(23);

    return ct_select_f32(r, sat, m);
}
__attribute__((noinline))
static float ct_relu(float x) {

    volatile float cubed = 0.044715f * x * x * x;
    volatile float z = GELU_CONST * (x + cubed);
    volatile float r = 0.5f * x * (1.0f + core(z));

    PAD_NOPS(6);
    return (x>0) ? x: 0;
}


// ---- sigmoid: branchless saturation outside LIMIT_F ----
__attribute__((noinline))
static float ct_sigmoid(float x) {
    volatile float r = 0.5f + 0.5f*core(0.5f*x);
    uint32_t m = ct_mask_abs_gt_limit_sigm(x); // 0xFFFFFFFF if |x| > LIMIT_F

    //sat = (x < 0) ? 0 : 1  without branches:
    uint32_t sx = f32_to_u32(x) >> 31;              // 1 if negative else 0
    uint32_t pos_mask = (uint32_t)(-(int32_t)(sx ^ 1u)); // 0xFFFFFFFF if x>=0 else 0


    float sat = u32_to_f32(0x3F800000u & pos_mask); // 1.0f or 0.0f
    PAD_NOPS(18);
    return ct_select_f32(r, sat, m);

}

__attribute__((noinline))
static float ct_swish(float x) {
    volatile float r = x * (0.5f + 0.5f * core(0.5f * x));

    uint32_t m = ct_mask_abs_gt_limit_swish(x);

    uint32_t sx = f32_to_u32(x) >> 31;
    uint32_t pos_mask = (uint32_t)(-(int32_t)(sx ^ 1u));


    float sat = u32_to_f32(f32_to_u32(x) & pos_mask);
    PAD_NOPS(18);

    return ct_select_f32(r, sat, m);
}


__attribute__((noinline))
static float ct_gelu(float x) {
    volatile float cubed = 0.044715f * x * x * x;
    volatile float z = GELU_CONST * (x + cubed);
    volatile float r = 0.5f * x * (1.0f + core(z));

    uint32_t m = ct_mask_abs_gt_limit_gelu(x);

    uint32_t sx = f32_to_u32(x) >> 31;
    uint32_t pos_mask = (uint32_t)(-(int32_t)(sx ^ 1u));

    // x >= 0 -> sat = x
    // x <  0 -> sat = 0
    float sat = u32_to_f32(f32_to_u32(x) & pos_mask);
    return ct_select_f32(r, sat, m);
}



#define TRIG_H() HAL_GPIO_WritePin(GPIOB, GPIO_PIN_1, GPIO_PIN_SET)
#define TRIG_L() HAL_GPIO_WritePin(GPIOB, GPIO_PIN_1, GPIO_PIN_RESET)
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* Configure the peripherals common clocks */
  //PeriphCommonClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  ///MX_I2C1_Init();
  //MX_I2S2_Init();
  //MX_I2S3_Init();
  //MX_SPI1_Init();
  //MX_USB_HOST_Init();
  /* USER CODE BEGIN 2 */

  dwt_init();
  volatile float z = ct_tanh(-8.0f);
  volatile float x1 = ct_sigmoid(-8.0f);
  volatile float c = ct_relu(-8.0f);
  volatile float k = sigmoid(8.0f);
  volatile float k1 = ct_swish(8.0f);
  volatile float k2 = ct_gelu(8.0f);


  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
	 g_idx = 0;

	 uint32_t prim = __get_PRIMASK();
	 __disable_irq();

	 for (int i = 0; i < N_X; i++) {
	      float x = X_START + (float)i * X_STEP;

	      for (int r = 0; r < REPEAT; r++) {

	           measure_barrier();
	           uint32_t start = dwt_cycles();

	           float y = ct_relu(x);
	          //float y = ct_sigmoid(x);
	           //float y = ct_tanh(x);
	           //float y = ct_swish(x);
	          //float y = ct_gelu(x);
	           g_sink = y;

	           measure_barrier();
	           uint32_t cyc = dwt_cycles() - start;

	           if (g_idx < (uint32_t)N_MEAS) {
	               g_cycles[g_idx] = cyc;
	               g_xvals[g_idx]  = x;
	               g_yvals[g_idx]  = y;
	               g_idx++;
	              }
	          }
	      }

	      if (!prim) {
	          __enable_irq();
	      }

	      __asm volatile("bkpt 0");
	      while (1) { }
	  }
    /* USER CODE END WHILE */

    //MX_USB_HOST_Process();

    /* USER CODE BEGIN 3 */
  /* USER CODE END 3 */
}


/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
	volatile uint32_t marker = 0x12345678;
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE2); // ok for 84MHz

  /* Use HSI (16 MHz) + PLL -> 84 MHz SYSCLK */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;

  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;

  /* VCO input = HSI / PLLM = 16 / 16 = 1 MHz
     VCO output = 1 MHz * PLLN = 1 * 336 = 336 MHz
     SYSCLK = VCO / PLLP = 336 / 4 = 84 MHz
     USB OTG FS clock = VCO / PLLQ = 336 / 7 = 48 MHz (close enough, but USB we don't use)
  */
  RCC_OscInitStruct.PLL.PLLM = 16;
  RCC_OscInitStruct.PLL.PLLN = 336;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV4;
  RCC_OscInitStruct.PLL.PLLQ = 7;

  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  RCC_ClkInitStruct.ClockType =
      RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;

  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;   // HCLK = 84 MHz
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;    // PCLK1 = 42 MHz
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;    // PCLK2 = 84 MHz

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}
/**
  * @brief Peripherals Common Clock Configuration
  * @retval None
  */
void PeriphCommonClock_Config(void)
{
  RCC_PeriphCLKInitTypeDef PeriphClkInitStruct = {0};

  /** Initializes the peripherals clock
  */
  PeriphClkInitStruct.PeriphClockSelection = RCC_PERIPHCLK_I2S;
  PeriphClkInitStruct.PLLI2S.PLLI2SN = 200;
  PeriphClkInitStruct.PLLI2S.PLLI2SM = 5;
  PeriphClkInitStruct.PLLI2S.PLLI2SR = 2;
  if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief I2C1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C1_Init(void)
{

  /* USER CODE BEGIN I2C1_Init 0 */

  /* USER CODE END I2C1_Init 0 */

  /* USER CODE BEGIN I2C1_Init 1 */

  /* USER CODE END I2C1_Init 1 */
  hi2c1.Instance = I2C1;
  hi2c1.Init.ClockSpeed = 100000;
  hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2;
  hi2c1.Init.OwnAddress1 = 0;
  hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c1.Init.OwnAddress2 = 0;
  hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C1_Init 2 */

  /* USER CODE END I2C1_Init 2 */

}

/**
  * @brief I2S2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2S2_Init(void)
{

  /* USER CODE BEGIN I2S2_Init 0 */

  /* USER CODE END I2S2_Init 0 */

  /* USER CODE BEGIN I2S2_Init 1 */

  /* USER CODE END I2S2_Init 1 */
  hi2s2.Instance = SPI2;
  hi2s2.Init.Mode = I2S_MODE_MASTER_TX;
  hi2s2.Init.Standard = I2S_STANDARD_PHILIPS;
  hi2s2.Init.DataFormat = I2S_DATAFORMAT_16B;
  hi2s2.Init.MCLKOutput = I2S_MCLKOUTPUT_DISABLE;
  hi2s2.Init.AudioFreq = I2S_AUDIOFREQ_96K;
  hi2s2.Init.CPOL = I2S_CPOL_LOW;
  hi2s2.Init.ClockSource = I2S_CLOCK_PLL;
  hi2s2.Init.FullDuplexMode = I2S_FULLDUPLEXMODE_ENABLE;
  if (HAL_I2S_Init(&hi2s2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2S2_Init 2 */

  /* USER CODE END I2S2_Init 2 */

}

/**
  * @brief I2S3 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2S3_Init(void)
{

  /* USER CODE BEGIN I2S3_Init 0 */

  /* USER CODE END I2S3_Init 0 */

  /* USER CODE BEGIN I2S3_Init 1 */

  /* USER CODE END I2S3_Init 1 */
  hi2s3.Instance = SPI3;
  hi2s3.Init.Mode = I2S_MODE_MASTER_TX;
  hi2s3.Init.Standard = I2S_STANDARD_PHILIPS;
  hi2s3.Init.DataFormat = I2S_DATAFORMAT_16B;
  hi2s3.Init.MCLKOutput = I2S_MCLKOUTPUT_ENABLE;
  hi2s3.Init.AudioFreq = I2S_AUDIOFREQ_96K;
  hi2s3.Init.CPOL = I2S_CPOL_LOW;
  hi2s3.Init.ClockSource = I2S_CLOCK_PLL;
  hi2s3.Init.FullDuplexMode = I2S_FULLDUPLEXMODE_DISABLE;
  if (HAL_I2S_Init(&hi2s3) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2S3_Init 2 */

  /* USER CODE END I2S3_Init 2 */

}

/**
  * @brief SPI1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_SPI1_Init(void)
{

  /* USER CODE BEGIN SPI1_Init 0 */

  /* USER CODE END SPI1_Init 0 */

  /* USER CODE BEGIN SPI1_Init 1 */

  /* USER CODE END SPI1_Init 1 */
  /* SPI1 parameter configuration*/
  hspi1.Instance = SPI1;
  hspi1.Init.Mode = SPI_MODE_MASTER;
  hspi1.Init.Direction = SPI_DIRECTION_2LINES;
  hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi1.Init.NSS = SPI_NSS_SOFT;
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_2;
  hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1.Init.CRCPolynomial = 10;
  if (HAL_SPI_Init(&hspi1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN SPI1_Init 2 */

  /* USER CODE END SPI1_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOE_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(CS_I2C_SPI_GPIO_Port, CS_I2C_SPI_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(OTG_FS_PowerSwitchOn_GPIO_Port, OTG_FS_PowerSwitchOn_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOD, LD4_Pin|LD3_Pin|LD5_Pin|LD6_Pin
                          |Audio_RST_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin : DATA_Ready_Pin */
  GPIO_InitStruct.Pin = DATA_Ready_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(DATA_Ready_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : CS_I2C_SPI_Pin */
  GPIO_InitStruct.Pin = CS_I2C_SPI_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(CS_I2C_SPI_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : INT1_Pin INT2_Pin MEMS_INT2_Pin */
  GPIO_InitStruct.Pin = INT1_Pin|INT2_Pin|MEMS_INT2_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_EVT_RISING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOE, &GPIO_InitStruct);

  /*Configure GPIO pin : OTG_FS_PowerSwitchOn_Pin */
  GPIO_InitStruct.Pin = OTG_FS_PowerSwitchOn_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(OTG_FS_PowerSwitchOn_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : PA0 */
  GPIO_InitStruct.Pin = GPIO_PIN_0;
  GPIO_InitStruct.Mode = GPIO_MODE_EVT_RISING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /*Configure GPIO pins : LD4_Pin LD3_Pin LD5_Pin LD6_Pin
                           Audio_RST_Pin */
  GPIO_InitStruct.Pin = LD4_Pin|LD3_Pin|LD5_Pin|LD6_Pin
                          |Audio_RST_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOD, &GPIO_InitStruct);

  /*Configure GPIO pin : OTG_FS_OverCurrent_Pin */
  GPIO_InitStruct.Pin = OTG_FS_OverCurrent_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(OTG_FS_OverCurrent_GPIO_Port, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
