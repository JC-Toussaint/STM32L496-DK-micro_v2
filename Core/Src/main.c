/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * Carte 32L496GDISCOVERY (STM32L496AGI6, Cortex-M4 80 MHz, 1 Mo flash, 320 Ko RAM)
  *  - affiche "Hello World!" sur l'ecran 240x240 (ST7789H2 via FMC)
  *  - acquiert les 2 micros MEMS numeriques (MP34DT01) via le DFSDM, a 16 kHz
  *  - affiche 2 vu-metres (un par micro) avec leur valeur crete
  *  v2 : utilise la PSRAM externe de 1 Mo (IS66WV51216EBLL, FMC banque 1 NE2)
  *  - test complet de la PSRAM au demarrage
  *  - enregistrement continu des 2 micros dans un anneau d'environ 16 s en PSRAM
  *  - chronogramme de l'enveloppe des 16 s, relu depuis la PSRAM
  *  - SEL du joystick : pause / reprise de l'enregistrement (pour relire la
  *    PSRAM au debugger et la convertir en WAV, voir scripts/psram_to_wav.py)
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include <string.h>
#include "stm32l496g_discovery.h"
#include "stm32l496g_discovery_lcd.h"
#include "stm32l496g_discovery_audio.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
/* En-tete de l'enregistrement, place au debut de la PSRAM (bloc 0).
   Il rend un dump brut de la PSRAM autosuffisant pour scripts/psram_to_wav.py. */
typedef struct
{
  uint32_t magic;            /* REC_MAGIC ("PSRM")                              */
  uint32_t version;          /* format de l'en-tete                             */
  uint32_t sample_rate;      /* Hz                                              */
  uint32_t channels;         /* nombre de micros, echantillons int16 entrelaces */
  uint32_t frames_per_block; /* trames (echantillons par micro) par bloc        */
  uint32_t data_offset;      /* debut des donnees, en octets depuis 0x64000000  */
  uint32_t ring_blocks;      /* taille de l'anneau, en blocs                    */
  uint32_t write_block;      /* prochain bloc a ecrire (0..ring_blocks-1)       */
  uint32_t blocks_written;   /* nombre total de blocs ecrits depuis le reset    */
} RecHeader_t;
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* Audio : 2 micros MEMS numeriques MP34DT01 (gauche + droite) sur la meme ligne
   de donnees PDM (PC7), demultiplexes par 2 canaux DFSDM (front montant / descendant) */
#define MIC_NB_CHANNELS      2U                       /* 2 micros = stereo                 */
#define MIC_SAMPLE_RATE      BSP_AUDIO_FREQUENCY_16K  /* 16 kHz par micro                  */
#define MIC_FRAMES_PER_HALF  256U                     /* 256 echantillons/micro = 16 ms    */
#define MIC_BUFFER_SIZE      (2U * MIC_FRAMES_PER_HALF * MIC_NB_CHANNELS) /* en mots 16 bits */

/* PSRAM IS66WV51216EBLL : 512K x 16 bits = 1 Mo, FMC banque 1 NE2 (0x64000000) */
#define PSRAM_BASE           0x64000000U
#define PSRAM_SIZE_MAX       (1024U * 1024U)
/* Enregistrement : 1 bloc = 1 demi-buffer audio = 256 trames x 2 micros x 2 octets = 1 Ko (16 ms) */
#define REC_BLOCK_BYTES      (MIC_FRAMES_PER_HALF * MIC_NB_CHANNELS * sizeof(int16_t))
#define REC_DATA_OFFSET      REC_BLOCK_BYTES          /* bloc 0 reserve a l'en-tete */
#define REC_MAGIC            0x4D525350U              /* "PSRM" en little endian    */
#define REC_VERSION          1U

/* Mise en page de l'ecran 240x240 */
#define TITLE_Y              4U
#define SUBTITLE_Y           32U
#define PSRAM_Y              48U
#define BAR_X                32U
#define BAR_W                200U
#define BAR_H                20U
#define BAR_Y0               66U
#define BAR_DY               26U
#define REC_Y                120U
/* Chronogramme : 1 colonne = enveloppe de plusieurs blocs, une trace par micro */
#define PLOT_W_MAX           228U                     /* centre en x selon plot_w   */
#define PLOT_Y0              137U                     /* cadre de 137 a 235          */
#define PLOT_H               99U
#define PLOT_HALF            22U                      /* demi-hauteur d'une trace    */
#define PLOT_DY              50U                      /* ecart entre les 2 traces    */
#define PLOT_FLOOR_Q2        24U                      /* 4*log2 : sous 2^6, rien     */
#define PLOT_MAX_Q2          60U                      /* 4*log2(32768)               */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
/* USER CODE BEGIN PV */
/* Buffer circulaire stereo entrelace [M1 M2][M1 M2]... rempli par le BSP audio :
 *   M1 = micro gauche (DFSDM canal 3, filtre 0), M2 = micro droit (DFSDM canal 2, filtre 1) */
static int16_t mic_buffer[MIC_BUFFER_SIZE] __attribute__((aligned(4)));

/* Crete (valeur absolue max) de chaque micro sur le dernier demi-buffer, mise a jour sous IT */
static volatile uint16_t mic_peak[MIC_NB_CHANNELS];
static volatile uint8_t  mic_data_ready = 0;

static const char *const mic_label[MIC_NB_CHANNELS] = { "M1", "M2" };
static const uint16_t    mic_color[MIC_NB_CHANNELS] = { LCD_COLOR_GREEN, LCD_COLOR_CYAN };

/* PSRAM et enregistrement */
static volatile RecHeader_t *const rec_hdr = (volatile RecHeader_t *)PSRAM_BASE;
static uint32_t psram_size = 0;          /* taille detectee et testee (octets), 0 = en defaut */
static SRAM_HandleTypeDef hpsram;        /* FMC banque 1, NE2                                */
static char     psram_err[64] = "";      /* diagnostic du test, affiche en cas d'echec       */
static uint32_t rec_ring_blocks = 0;     /* taille de l'anneau en blocs                      */
static uint32_t rec_blocks_per_col = 1;  /* blocs par colonne du chronogramme                */
static uint32_t plot_w = 0;              /* largeur du chronogramme en colonnes              */
static uint32_t plot_x0 = 0;             /* abscisse de la colonne 0                         */
static volatile uint8_t  rec_enabled = 0;
static volatile uint8_t  rec_paused = 0;
static volatile uint32_t rec_write_block = 0;  /* modifies sous IT uniquement */
static volatile uint32_t rec_total = 0;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */
static void App_LCD_Init(void);
static uint8_t App_Mic_Init(void);
static void App_Mic_ProcessHalf(const int16_t *buf);
static void App_Mic_HalfTransfer(void);
static void App_Mic_TransferComplete(void);
static void App_LCD_DrawLevels(void);
static uint32_t App_PSRAM_Init(void);
static void App_PSRAM_FMC_Init(void);
static void App_Rec_Init(void);
static void App_Rec_Store(const int16_t *buf);
static void App_Rec_SetPaused(uint8_t paused);
static void App_Plot_Update(void);
static void App_Plot_Column(uint32_t col, uint32_t first_block);
static void App_LCD_DrawRecStatus(void);
static void App_Joy_Poll(void);
static uint32_t App_Log2Q2(uint32_t x);
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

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

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* USER CODE BEGIN 2 */
  /* LED2 (verte, PB13) pilotee directement en GPIO : utilisable avant l'ecran.
     LED1 (orange) passe par l'expandeur d'E/S MFX, initialise par BSP_LCD_Init(). */
  BSP_LED_Init(LED2);

  /* ---- Ecran : "Hello World" ---- */
  App_LCD_Init();

  /* ---- PSRAM : init FMC NE2, test, preparation de l'anneau ---- */
  App_Rec_Init();

  /* Joystick en GPIO (scrute dans la boucle) : SEL = pause / reprise */
  BSP_JOY_Init(JOY_MODE_GPIO);

  /* ---- Les 2 microphones ---- */
  if (App_Mic_Init() != AUDIO_OK)
  {
    rec_enabled = 0;
    BSP_LCD_SetTextColor(LCD_COLOR_RED);
    BSP_LCD_SetFont(&Font16);
    BSP_LCD_DisplayStringAt(0, REC_Y - 2U, (uint8_t *)"Erreur init audio", CENTER_MODE);
  }
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    /* Rafraichit les vu-metres quand un nouveau bloc audio est disponible */
    if (mic_data_ready)
    {
      mic_data_ready = 0;
      App_LCD_DrawLevels();
    }

    /* Nouvelles colonnes du chronogramme, relues depuis la PSRAM */
    App_Plot_Update();

    App_Joy_Poll();
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  *        MSI 8 MHz -> PLL (M=1, N=20, R=2) -> SYSCLK = HCLK = 80 MHz.
  *        L'entree PLL a 8 MHz est imposee par le BSP audio : il configure
  *        PLLSAI2 (N=43, P=7 -> 49,14 MHz) en supposant cette frequence d'entree,
  *        horloge dont le DFSDM tire l'horloge des micros (2,048 MHz a 16 kHz).
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  if (HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType      = RCC_OSCILLATORTYPE_MSI;
  RCC_OscInitStruct.MSIState            = RCC_MSI_ON;
  RCC_OscInitStruct.MSICalibrationValue = RCC_MSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.MSIClockRange       = RCC_MSIRANGE_7;   /* 8 MHz : ne pas modifier (BSP audio) */
  RCC_OscInitStruct.PLL.PLLState        = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource       = RCC_PLLSOURCE_MSI;
  RCC_OscInitStruct.PLL.PLLM            = 1;
  RCC_OscInitStruct.PLL.PLLN            = 20;
  RCC_OscInitStruct.PLL.PLLP            = RCC_PLLP_DIV7;
  RCC_OscInitStruct.PLL.PLLQ            = RCC_PLLQ_DIV4;
  RCC_OscInitStruct.PLL.PLLR            = RCC_PLLR_DIV2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
                                   | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider  = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_4) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */
/**
  * @brief  Initialise l'ecran 240x240 et affiche "Hello World".
  *         BSP_LCD_Init() initialise aussi l'expandeur d'E/S MFX (I2C2),
  *         qui pilote le reset de l'ecran et la LED LD1.
  */
static void App_LCD_Init(void)
{
  if (BSP_LCD_Init() != LCD_OK)
  {
    /* Ecran non detecte : LD2 clignote vite */
    while (1)
    {
      BSP_LED_Toggle(LED2);
      HAL_Delay(100);
    }
  }

  BSP_LCD_Clear(LCD_COLOR_BLACK);
  BSP_LCD_SetBackColor(LCD_COLOR_BLACK);

  BSP_LCD_SetTextColor(LCD_COLOR_WHITE);
  BSP_LCD_SetFont(&Font24);
  BSP_LCD_DisplayStringAt(0, TITLE_Y, (uint8_t *)"Hello World!", CENTER_MODE);

  BSP_LCD_SetTextColor(LCD_COLOR_LIGHTGRAY);
  BSP_LCD_SetFont(&Font12);
  BSP_LCD_DisplayStringAt(0, SUBTITLE_Y, (uint8_t *)"L496G-DISCO - 2 micros + PSRAM", CENTER_MODE);

  /* Etiquettes et cadres des vu-metres */
  BSP_LCD_SetFont(&Font16);
  for (uint32_t ch = 0; ch < MIC_NB_CHANNELS; ch++)
  {
    uint16_t y = BAR_Y0 + ch * BAR_DY;
    BSP_LCD_SetTextColor(mic_color[ch]);
    BSP_LCD_DisplayStringAt(6, y + (BAR_H - 16U) / 2U, (uint8_t *)mic_label[ch], LEFT_MODE);
    BSP_LCD_SetTextColor(LCD_COLOR_GRAY);
    BSP_LCD_DrawRect(BAR_X - 2U, y - 2U, BAR_W + 3U, BAR_H + 3U);
  }
}

/**
  * @brief  Configure le DFSDM pour les 2 micros numeriques (stereo) et demarre
  *         l'acquisition DMA circulaire.
  */
static uint8_t App_Mic_Init(void)
{
  /* INPUT_DEVICE_DIGITAL_MIC = MIC1 + MIC2 -> 2 canaux, 16 bits */
  if (BSP_AUDIO_IN_InitEx(INPUT_DEVICE_DIGITAL_MIC, MIC_SAMPLE_RATE,
                          DEFAULT_AUDIO_IN_BIT_RESOLUTION, MIC_NB_CHANNELS) != AUDIO_OK)
  {
    return AUDIO_ERROR;
  }

  /* Contrairement au BSP F7, celui de la L496 n'appelle les callbacks
     demi-buffer / buffer plein que s'ils sont enregistres explicitement. */
  BSP_AUDIO_IN_RegisterCallbacks(NULL, App_Mic_HalfTransfer, App_Mic_TransferComplete);

  /* Taille exprimee en nombre de mots de 16 bits (tous canaux confondus).
     Le BSP alloue en plus 2 buffers DMA de 32 bits par malloc (4 Ko au total). */
  return BSP_AUDIO_IN_Record((uint16_t *)mic_buffer, MIC_BUFFER_SIZE);
}

/**
  * @brief  Analyse un demi-buffer (appele sous interruption DMA).
  *         C'est ici qu'on peut ajouter son propre traitement (filtrage,
  *         formation de voie, detection...) : buf[n * 2 + ch] = echantillon n du micro ch.
  */
static void App_Mic_ProcessHalf(const int16_t *buf)
{
  uint16_t peak[MIC_NB_CHANNELS] = {0};

  for (uint32_t n = 0; n < MIC_FRAMES_PER_HALF; n++)
  {
    for (uint32_t ch = 0; ch < MIC_NB_CHANNELS; ch++)
    {
      int32_t s = buf[n * MIC_NB_CHANNELS + ch];
      uint16_t a = (uint16_t)((s < 0) ? -s : s);
      if (a > peak[ch])
      {
        peak[ch] = a;
      }
    }
  }

  for (uint32_t ch = 0; ch < MIC_NB_CHANNELS; ch++)
  {
    mic_peak[ch] = peak[ch];
  }
  mic_data_ready = 1;

  /* v2 : copie du bloc dans l'anneau en PSRAM */
  if (rec_enabled && !rec_paused)
  {
    App_Rec_Store(buf);
  }
}

/* Callbacks enregistres aupres du BSP audio, appeles depuis l'IT DMA1_Channel4/5
   une fois que les 2 canaux ont ete convertis dans mic_buffer */
static void App_Mic_HalfTransfer(void)
{
  App_Mic_ProcessHalf(&mic_buffer[0]);
}

static void App_Mic_TransferComplete(void)
{
  App_Mic_ProcessHalf(&mic_buffer[MIC_BUFFER_SIZE / 2U]);
}

/**
  * @brief  Dessine un vu-metre logarithmique par micro (6 dB par graduation de bit,
  *         echelle 0..15 bits soit ~90 dB) avec une decroissance douce.
  */
static void App_LCD_DrawLevels(void)
{
  static uint16_t shown[MIC_NB_CHANNELS] = {0};
  char txt[8];

  BSP_LCD_SetFont(&Font12);
  for (uint32_t ch = 0; ch < MIC_NB_CHANNELS; ch++)
  {
    uint16_t peak = mic_peak[ch];

    /* log2 entier de la crete : nombre de bits significatifs (0..15) */
    uint32_t bits = 0;
    while ((bits < 15U) && (((uint32_t)peak >> bits) > 1U))
    {
      bits++;
    }
    uint16_t target = (uint16_t)((bits * BAR_W) / 15U);

    /* Montee instantanee, descente progressive */
    if (target >= shown[ch])
    {
      shown[ch] = target;
    }
    else
    {
      shown[ch] = (shown[ch] > target + 4U) ? (uint16_t)(shown[ch] - 4U) : target;
    }

    uint16_t y = BAR_Y0 + ch * BAR_DY;
    if (shown[ch] > 0U)
    {
      BSP_LCD_SetTextColor(mic_color[ch]);
      BSP_LCD_FillRect(BAR_X, y, shown[ch], BAR_H);
    }
    if (shown[ch] < BAR_W)
    {
      BSP_LCD_SetTextColor(LCD_COLOR_BLACK);
      BSP_LCD_FillRect(BAR_X + shown[ch], y, BAR_W - shown[ch], BAR_H);
    }

    /* Valeur crete numerique en surimpression */
    snprintf(txt, sizeof(txt), "%5u", (unsigned)peak);
    BSP_LCD_SetTextColor(LCD_COLOR_WHITE);
    BSP_LCD_SetBackColor((shown[ch] > BAR_W - 40U) ? mic_color[ch] : LCD_COLOR_BLACK);
    BSP_LCD_DisplayStringAt(BAR_X + BAR_W - 38U, y + (BAR_H - 12U) / 2U, (uint8_t *)txt, LEFT_MODE);
    BSP_LCD_SetBackColor(LCD_COLOR_BLACK);
  }
}

/* ========================================================================== */
/*                         v2 : PSRAM et enregistrement                       */
/* ========================================================================== */

/**
  * @brief  Configure le FMC pour la PSRAM IS66WV51216EBLL (banque 1, NE2).
  *         On n'utilise pas BSP_SRAM_Init() : ce driver ST n'est appele par aucun
  *         exemple ni aucune demo de la carte, et il laisse AddressHoldTime,
  *         CLKDivision et DataLatency a 0. Comme FMC_NORSRAM_Timing_Init() ecrit
  *         (CLKDivision - 1) et (DataLatency - 2), BTR2 recoit alors 0xFFF00000 en plus.
  *         Cette init suit l'exemple ST FMC_SRAM de la carte, avec des timings plus larges.
  *         Les broches communes avec l'ecran (D0-D15, NOE, NWE, A18) sont deja
  *         configurees par BSP_LCD_Init() : on les reconfigure a l'identique.
  */
static void App_PSRAM_FMC_Init(void)
{
  GPIO_InitTypeDef gpio = {0};
  FMC_NORSRAM_TimingTypeDef timing = {0};

  __HAL_RCC_FMC_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOE_CLK_ENABLE();
  __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOG_CLK_ENABLE();
  __HAL_RCC_PWR_CLK_ENABLE();
  HAL_PWREx_EnableVddIO2();                /* le port G est alimente par VDDIO2 */

  gpio.Mode      = GPIO_MODE_AF_PP;
  gpio.Pull      = GPIO_PULLUP;
  gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
  gpio.Alternate = GPIO_AF12_FMC;

  /* Adresses A0-A9 (PF0-5, PF12-15), A10-A15 (PG0-5), A16-A18 (PD11-13) */
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 |
             GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
  HAL_GPIO_Init(GPIOF, &gpio);
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5;
  HAL_GPIO_Init(GPIOG, &gpio);
  gpio.Pin = GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13;
  HAL_GPIO_Init(GPIOD, &gpio);
  /* Donnees D0-D3, D13-D15 (PD0, 1, 8, 9, 10, 14, 15), D4-D12 (PE7-15), NOE/NWE (PD4/5) */
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_8 | GPIO_PIN_9 |
             GPIO_PIN_10 | GPIO_PIN_14 | GPIO_PIN_15;
  HAL_GPIO_Init(GPIOD, &gpio);
  gpio.Pin = GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 |
             GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
  HAL_GPIO_Init(GPIOE, &gpio);
  /* NBL0/NBL1 (PE0/PE1), NE2 (PG9) */
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1;
  HAL_GPIO_Init(GPIOE, &gpio);
  gpio.Pin = GPIO_PIN_9;
  HAL_GPIO_Init(GPIOG, &gpio);

  /* Timings en mode A, HCLK = 80 MHz (12,5 ns) : composant -70 (tAA = 70 ns, tPWE >= 50 ns)
     ADDSET 4 (50 ns) + DATAST 6 (75 ns) : lecture en 125 ns, impulsion NWE de 87 ns. */
  timing.AddressSetupTime      = 4;
  timing.AddressHoldTime       = 1;      /* ignore en mode A, mais valeur valide   */
  timing.DataSetupTime         = 6;
  timing.BusTurnAroundDuration = 1;
  timing.CLKDivision           = 2;      /* ignore en asynchrone, mais doit etre >= 1 */
  timing.DataLatency           = 2;      /* idem, doit etre >= 2                    */
  timing.AccessMode            = FMC_ACCESS_MODE_A;

  hpsram.Instance                = FMC_NORSRAM_DEVICE;
  hpsram.Extended                = FMC_NORSRAM_EXTENDED_DEVICE;
  hpsram.Init.NSBank             = FMC_NORSRAM_BANK2;
  hpsram.Init.DataAddressMux     = FMC_DATA_ADDRESS_MUX_DISABLE;
  hpsram.Init.MemoryType         = FMC_MEMORY_TYPE_SRAM;
  hpsram.Init.MemoryDataWidth    = FMC_NORSRAM_MEM_BUS_WIDTH_16;
  hpsram.Init.BurstAccessMode    = FMC_BURST_ACCESS_MODE_DISABLE;
  hpsram.Init.WaitSignalPolarity = FMC_WAIT_SIGNAL_POLARITY_LOW;
  hpsram.Init.WaitSignalActive   = FMC_WAIT_TIMING_BEFORE_WS;
  hpsram.Init.WriteOperation     = FMC_WRITE_OPERATION_ENABLE;
  hpsram.Init.WaitSignal         = FMC_WAIT_SIGNAL_DISABLE;
  hpsram.Init.ExtendedMode       = FMC_EXTENDED_MODE_DISABLE;
  hpsram.Init.AsynchronousWait   = FMC_ASYNCHRONOUS_WAIT_DISABLE;
  hpsram.Init.WriteBurst         = FMC_WRITE_BURST_DISABLE;
  hpsram.Init.ContinuousClock    = FMC_CONTINUOUS_CLOCK_SYNC_ONLY;
  hpsram.Init.WriteFifo          = FMC_WRITE_FIFO_DISABLE;   /* comme l'ecran (BCR1 commun) */
  hpsram.Init.PageSize           = FMC_PAGE_SIZE_NONE;

  if (HAL_SRAM_Init(&hpsram, &timing, &timing) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief  Initialise puis teste la PSRAM, en 4 etapes. La premiere qui echoue
  *         remplit psram_err avec un diagnostic precis :
  *         1) bus de donnees : un 1 qui se deplace sur les 16 bits, a l'adresse 0
  *            (« lu FFFF » partout = la memoire ne repond pas : NE2, NOE, alimentation) ;
  *         2) taille : si l'ecriture a +512 Ko ecrase l'adresse 0, la memoire ne
  *            fait que 512 Ko ;
  *         3) lignes d'adresse : une ecriture a l'offset 2^k ne doit modifier
  *            que cette case (detecte une ligne Ak collee ou en court-circuit) ;
  *         4) test complet : motif dependant de l'adresse, puis son complement.
  * @retval Taille utilisable en octets, 0 si la PSRAM est en defaut.
  */
static uint32_t App_PSRAM_Init(void)
{
  volatile uint16_t *const p16 = (volatile uint16_t *)PSRAM_BASE;
  volatile uint32_t *const p32 = (volatile uint32_t *)PSRAM_BASE;
  uint32_t size = PSRAM_SIZE_MAX;

  App_PSRAM_FMC_Init();

  /* 1) Bus de donnees */
  for (uint32_t b = 0; b < 16U; b++)
  {
    uint16_t v = (uint16_t)(1U << b);
    p16[0] = v;
    p16[1] = (uint16_t)~v;               /* evite de relire la valeur restee sur le bus */
    uint16_t r = p16[0];
    if (r != v)
    {
      snprintf(psram_err, sizeof(psram_err), "PSRAM D%lu: ecrit %04X lu %04X",
               (unsigned long)b, (unsigned)v, (unsigned)r);
      return 0;
    }
  }

  /* 2) Taille */
  p16[0] = 0x1234U;
  p16[(PSRAM_SIZE_MAX / 2U) / sizeof(uint16_t)] = 0xABCDU;
  if (p16[0] == 0xABCDU)
  {
    size = PSRAM_SIZE_MAX / 2U;
  }

  /* 3) Lignes d'adresse : offsets (en mots de 16 bits) 0 et 2^k, k = 0..nlines-1 */
  const uint32_t nlines = (size == PSRAM_SIZE_MAX) ? 19U : 18U;
  for (uint32_t k = 0; k < nlines; k++)
  {
    p16[1UL << k] = 0xAAAAU;
  }
  p16[0] = 0x5555U;
  for (uint32_t k = 0; k < nlines; k++)
  {
    if (p16[1UL << k] != 0xAAAAU)
    {
      snprintf(psram_err, sizeof(psram_err), "PSRAM A%lu: replie sur 0", (unsigned long)k);
      return 0;
    }
  }
  p16[0] = 0xAAAAU;
  for (uint32_t k = 0; k < nlines; k++)
  {
    p16[1UL << k] = 0x5555U;
    for (uint32_t j = 0; j < nlines; j++)
    {
      if ((j != k) && (p16[1UL << j] != 0xAAAAU))
      {
        snprintf(psram_err, sizeof(psram_err), "PSRAM A%lu-A%lu court-circuit",
                 (unsigned long)k, (unsigned long)j);
        return 0;
      }
    }
    if (p16[0] != 0xAAAAU)
    {
      snprintf(psram_err, sizeof(psram_err), "PSRAM A%lu: collee a 0", (unsigned long)k);
      return 0;
    }
    p16[1UL << k] = 0xAAAAU;
  }

  /* 4) Test complet, en mots de 32 bits (le FMC fait 2 acces 16 bits) */
  const uint32_t nwords = size / sizeof(uint32_t);
  for (uint32_t pass = 0; pass < 2U; pass++)
  {
    const uint32_t inv = (pass == 0U) ? 0x00000000U : 0xFFFFFFFFU;
    for (uint32_t i = 0; i < nwords; i++)
    {
      p32[i] = (i * 0x9E3779B1U + 0x12345678U) ^ inv;
    }
    for (uint32_t i = 0; i < nwords; i++)
    {
      uint32_t expected = (i * 0x9E3779B1U + 0x12345678U) ^ inv;
      uint32_t r = p32[i];
      if (r != expected)
      {
        snprintf(psram_err, sizeof(psram_err), "PSRAM @%05lX: %08lX/%08lX",
                 (unsigned long)(i * sizeof(uint32_t)), (unsigned long)r, (unsigned long)expected);
        return 0;
      }
    }
  }
  return size;
}

/**
  * @brief  Teste la PSRAM, dimensionne l'anneau d'enregistrement et le
  *         chronogramme, ecrit l'en-tete et dessine le cadre du chronogramme.
  */
static void App_Rec_Init(void)
{
  char txt[40];

  BSP_LCD_SetFont(&Font12);
  BSP_LCD_SetTextColor(LCD_COLOR_YELLOW);
  BSP_LCD_DisplayStringAt(0, PSRAM_Y, (uint8_t *)"Test PSRAM...", CENTER_MODE);

  psram_size = App_PSRAM_Init();

  BSP_LCD_SetTextColor(LCD_COLOR_BLACK);
  BSP_LCD_FillRect(0, PSRAM_Y, 240, 12);
  if (psram_size == 0U)
  {
    BSP_LCD_SetTextColor(LCD_COLOR_RED);
    BSP_LCD_DisplayStringAt(0, PSRAM_Y, (uint8_t *)psram_err, CENTER_MODE);
    rec_enabled = 0;
    return;
  }

  /* Anneau : tous les blocs apres l'en-tete, arrondis a un nombre entier de
     colonnes pour qu'une colonne de l'ecran corresponde toujours aux memes blocs.
     1 Mo : 1023 blocs dispo -> 5 blocs/colonne, 204 colonnes, 1020 blocs (16,3 s). */
  uint32_t avail = psram_size / REC_BLOCK_BYTES - 1U;
  rec_blocks_per_col = (avail + PLOT_W_MAX - 1U) / PLOT_W_MAX;
  plot_w = avail / rec_blocks_per_col;
  rec_ring_blocks = plot_w * rec_blocks_per_col;
  plot_x0 = (240U - plot_w) / 2U;
  rec_write_block = 0;
  rec_total = 0;

  rec_hdr->magic            = REC_MAGIC;
  rec_hdr->version          = REC_VERSION;
  rec_hdr->sample_rate      = MIC_SAMPLE_RATE;
  rec_hdr->channels         = MIC_NB_CHANNELS;
  rec_hdr->frames_per_block = MIC_FRAMES_PER_HALF;
  rec_hdr->data_offset      = REC_DATA_OFFSET;
  rec_hdr->ring_blocks      = rec_ring_blocks;
  rec_hdr->write_block      = 0;
  rec_hdr->blocks_written   = 0;

  /* Duree de l'anneau en dixiemes de seconde (pas de printf flottant avec nano) */
  uint32_t ds = (rec_ring_blocks * MIC_FRAMES_PER_HALF * 10U) / MIC_SAMPLE_RATE;
  snprintf(txt, sizeof(txt), "PSRAM %lu Ko OK - anneau %lu.%lu s",
           (unsigned long)(psram_size / 1024U), (unsigned long)(ds / 10U), (unsigned long)(ds % 10U));
  BSP_LCD_SetTextColor(LCD_COLOR_LIGHTGRAY);
  BSP_LCD_DisplayStringAt(0, PSRAM_Y, (uint8_t *)txt, CENTER_MODE);

  /* Cadre du chronogramme et curseur d'ecriture en colonne 0 */
  BSP_LCD_SetTextColor(LCD_COLOR_GRAY);
  BSP_LCD_DrawRect(plot_x0 - 1U, PLOT_Y0, plot_w + 1U, PLOT_H);
  BSP_LCD_SetTextColor(LCD_COLOR_WHITE);
  BSP_LCD_DrawVLine(plot_x0, PLOT_Y0 + 1U, PLOT_H - 1U);

  rec_enabled = 1;
  App_Rec_SetPaused(0);
}

/**
  * @brief  Copie un demi-buffer audio (1 Ko) dans le bloc courant de l'anneau.
  *         Appele sous IT DMA : 256 ecritures 32 bits, environ 90 us a 80 MHz.
  */
static void App_Rec_Store(const int16_t *buf)
{
  uint32_t blk = rec_write_block;
  volatile uint32_t *dst = (volatile uint32_t *)(PSRAM_BASE + REC_DATA_OFFSET + blk * REC_BLOCK_BYTES);
  const uint32_t *src = (const uint32_t *)buf;   /* mic_buffer est aligne sur 4 */

  for (uint32_t i = 0; i < REC_BLOCK_BYTES / sizeof(uint32_t); i++)
  {
    dst[i] = src[i];
  }

  blk++;
  if (blk >= rec_ring_blocks)
  {
    blk = 0;
  }
  rec_write_block = blk;
  rec_total++;
  rec_hdr->write_block    = blk;
  rec_hdr->blocks_written = rec_total;
}

/**
  * @brief  Pause / reprise de l'enregistrement. LD2 allumee = enregistrement.
  *         En pause, le contenu de la PSRAM est fige : on peut l'exporter au debugger.
  */
static void App_Rec_SetPaused(uint8_t paused)
{
  rec_paused = paused;
  if (paused)
  {
    BSP_LED_Off(LED2);
  }
  else
  {
    BSP_LED_On(LED2);
  }
  App_LCD_DrawRecStatus();
}

/**
  * @brief  Dessine les colonnes du chronogramme dont tous les blocs sont en PSRAM.
  *         rec_total et la position dans l'anneau avancent ensemble, et l'anneau
  *         contient un nombre entier de colonnes : le bloc n (cumule) est donc
  *         a l'indice n % rec_ring_blocks, dans la colonne (n % rec_ring_blocks) / rec_blocks_per_col.
  */
static void App_Plot_Update(void)
{
  static uint32_t plotted = 0;   /* nombre cumule de blocs deja traces */

  if (!rec_enabled)
  {
    return;
  }

  /* Au plus 4 colonnes par passage, pour garder des vu-metres fluides */
  for (uint32_t k = 0; k < 4U; k++)
  {
    uint32_t total = rec_total;
    if (total - plotted < rec_blocks_per_col)
    {
      break;
    }
    /* Retard de plus d'un tour d'anneau (ne devrait pas arriver) : on se recale */
    if (total - plotted > rec_ring_blocks - rec_blocks_per_col)
    {
      plotted = total - (total % rec_blocks_per_col);
      continue;
    }
    uint32_t first = plotted % rec_ring_blocks;
    App_Plot_Column(first / rec_blocks_per_col, first);
    plotted += rec_blocks_per_col;
    App_LCD_DrawRecStatus();
  }
}

/**
  * @brief  Relit en PSRAM les blocs d'une colonne, calcule la crete de chaque
  *         micro et la trace (echelle log2), puis avance le curseur blanc.
  */
static void App_Plot_Column(uint32_t col, uint32_t first_block)
{
  const volatile int16_t *src =
      (const volatile int16_t *)(PSRAM_BASE + REC_DATA_OFFSET + first_block * REC_BLOCK_BYTES);
  const uint32_t nframes = rec_blocks_per_col * MIC_FRAMES_PER_HALF;
  uint32_t peak[MIC_NB_CHANNELS] = {0};

  for (uint32_t n = 0; n < nframes; n++)
  {
    for (uint32_t ch = 0; ch < MIC_NB_CHANNELS; ch++)
    {
      int32_t s = src[n * MIC_NB_CHANNELS + ch];
      uint32_t a = (uint32_t)((s < 0) ? -s : s);
      if (a > peak[ch])
      {
        peak[ch] = a;
      }
    }
  }

  uint16_t x = (uint16_t)(plot_x0 + col);
  BSP_LCD_SetTextColor(LCD_COLOR_BLACK);
  BSP_LCD_DrawVLine(x, PLOT_Y0 + 1U, PLOT_H - 1U);

  for (uint32_t ch = 0; ch < MIC_NB_CHANNELS; ch++)
  {
    uint16_t yc = (uint16_t)(PLOT_Y0 + 2U + PLOT_HALF + ch * PLOT_DY);
    uint32_t q = App_Log2Q2(peak[ch]);
    uint32_t a = (q > PLOT_FLOOR_Q2) ? ((q - PLOT_FLOOR_Q2) * PLOT_HALF) / (PLOT_MAX_Q2 - PLOT_FLOOR_Q2) : 0U;
    if (a > PLOT_HALF)
    {
      a = PLOT_HALF;
    }
    if (a == 0U)
    {
      BSP_LCD_DrawPixel(x, yc, LCD_COLOR_DARKGRAY);
    }
    else
    {
      BSP_LCD_SetTextColor(mic_color[ch]);
      BSP_LCD_DrawVLine(x, (uint16_t)(yc - a), (uint16_t)(2U * a + 1U));
    }
  }

  /* Curseur = position d'ecriture dans l'anneau */
  uint32_t next = (col + 1U < plot_w) ? col + 1U : 0U;
  BSP_LCD_SetTextColor(LCD_COLOR_WHITE);
  BSP_LCD_DrawVLine((uint16_t)(plot_x0 + next), PLOT_Y0 + 1U, PLOT_H - 1U);
}

/**
  * @brief  Ligne d'etat : enregistrement ou pause, duree disponible en PSRAM.
  */
static void App_LCD_DrawRecStatus(void)
{
  char txt[40];
  uint32_t total = rec_total;
  uint32_t blocks = (total < rec_ring_blocks) ? total : rec_ring_blocks;
  uint32_t ds = (blocks * MIC_FRAMES_PER_HALF * 10U) / MIC_SAMPLE_RATE;

  if (!rec_enabled)
  {
    return;
  }
  BSP_LCD_SetFont(&Font12);
  if (rec_paused)
  {
    snprintf(txt, sizeof(txt), "PAUSE %3lu.%lu s   SEL : reprise",
             (unsigned long)(ds / 10U), (unsigned long)(ds % 10U));
    BSP_LCD_SetTextColor(LCD_COLOR_YELLOW);
  }
  else
  {
    snprintf(txt, sizeof(txt), "ENREG %3lu.%lu s   SEL : pause  ",
             (unsigned long)(ds / 10U), (unsigned long)(ds % 10U));
    BSP_LCD_SetTextColor(LCD_COLOR_RED);
  }
  BSP_LCD_DisplayStringAt(6, REC_Y, (uint8_t *)txt, LEFT_MODE);
}

/**
  * @brief  Scrute le bouton SEL du joystick (PC13, actif a l'etat haut) :
  *         chaque appui bascule pause / enregistrement.
  */
static void App_Joy_Poll(void)
{
  static uint8_t  prev = 0;
  static uint32_t last_tick = 0;
  uint8_t sel = (BSP_JOY_GetState() == JOY_SEL) ? 1U : 0U;

  if (sel && !prev && ((HAL_GetTick() - last_tick) > 200U) && rec_enabled)
  {
    last_tick = HAL_GetTick();
    App_Rec_SetPaused(rec_paused ? 0U : 1U);
  }
  prev = sel;
}

/**
  * @brief  4*log2(x) avec une resolution d'un quart de bit (0 pour x <= 1).
  *         4*log2(32768) = 60.
  */
static uint32_t App_Log2Q2(uint32_t x)
{
  if (x < 2U)
  {
    return 0U;
  }
  uint32_t b = 31U - __CLZ(x);                         /* partie entiere      */
  uint32_t frac = (b >= 2U) ? ((x >> (b - 2U)) & 3U)   /* 2 bits de mantisse  */
                            : ((x << (2U - b)) & 3U);
  return b * 4U + frac;
}

/**
  * @brief  Remplace le BSP_ErrorHandler (__weak) du BSP : erreur d'acces a
  *         l'expandeur MFX / I2C2, ou debordement du traitement audio.
  *         Peut etre appele sous interruption : pas de HAL_Delay ici.
  */
void BSP_ErrorHandler(void)
{
  __disable_irq();
  while (1)
  {
    HAL_GPIO_TogglePin(LED2_GPIO_PORT, LED2_PIN);
    for (volatile uint32_t i = 0; i < 400000U; i++)
    {
    }
  }
}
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

#ifdef  USE_FULL_ASSERT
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
