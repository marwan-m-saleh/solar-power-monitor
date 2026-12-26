/* Solar Power Measurement System - STM32F401CCU6, HAL
 *
 * ADC1 inputs (12-bit, Vref = VDDA = 3.3 V):
 *   PA1 (IN1) = LM35 temperature sensor, 10 mV/degC
 *   PA3 (IN3) = LDR light divider
 *   PA4 (IN4) = ACS712-05B output via 10k (top) / 20k (bottom) divider
 *   PA5 (IN5) = solar panel voltage via 47k (top) / 10k (bottom) divider
 *
 * LCD 16x2, 4-bit mode: RS=PB0, E=PB1, D4..D7=PB4..PB7, RW=GND
 * Clock: internal HSI 16 MHz, no PLL. ADC clock = 16 MHz / 2 = 8 MHz.
 */
#include "main.h"
#include <stdio.h>

/* ---------------- Measurement constants ---------------- */
#define ADC_VREF_V        3.3f      /* VDDA / VREF+                          */
#define ADC_FULL_SCALE    4095.0f
#define ADC_SAMPLES       16U
#define ADC_DEBUG_SCREEN  0         /* 1: show raw ADC counts instead of values */

#define CH_LM35           ADC_CHANNEL_1   /* PA1 */
#define CH_LDR            ADC_CHANNEL_3   /* PA3 */
#define CH_ACS            ADC_CHANNEL_4   /* PA4 */
#define CH_PANEL          ADC_CHANNEL_5   /* PA5 */

#define PANEL_R_TOP       47000.0f  /* panel+ -> PA5                         */
#define PANEL_R_BOTTOM    10000.0f  /* PA5 -> GND                            */
#define PANEL_GAIN        ((PANEL_R_TOP + PANEL_R_BOTTOM) / PANEL_R_BOTTOM)  /* 5.7 */

#define ACS_R_TOP         10000.0f  /* VIOUT -> PA4                          */
#define ACS_R_BOTTOM      20000.0f  /* PA4 -> GND                            */
#define ACS_GAIN          ((ACS_R_TOP + ACS_R_BOTTOM) / ACS_R_BOTTOM)        /* 1.5 */
#define ACS_ZERO_V        2.5f      /* VCC/2 at 0 A (ACS712 powered at 5 V)  */
#define ACS_SENS_V_PER_A  0.185f    /* ACS712-05B: 185 mV/A                  */
#define ACS_DEADBAND_A    0.02f     /* readings below this show as 0.00 A    */

#define LM35_V_PER_C      0.010f

/* ---------------- Display timing ---------------- */
#define UPDATE_MS         1000U     /* refresh the readings once per second */
#define PAGE_MS           10000U    /* show each LCD page for 10 seconds    */

/* 0: LDR voltage rises with light (LDR on top, resistor to GND)
 * 1: LDR voltage falls with light (resistor on top, LDR to GND) */
#define LDR_INVERT        0

/* ---------------- LCD pins ---------------- */
#define LCD_PORT GPIOB
#define LCD_RS   GPIO_PIN_0
#define LCD_E    GPIO_PIN_1
#define LCD_D4   GPIO_PIN_4
#define LCD_D5   GPIO_PIN_5
#define LCD_D6   GPIO_PIN_6
#define LCD_D7   GPIO_PIN_7
#define LCD_ALL  (LCD_RS | LCD_E | LCD_D4 | LCD_D5 | LCD_D6 | LCD_D7)

ADC_HandleTypeDef hadc1;
static volatile uint8_t adc_fault = 0;

void SystemClock_Config(void);
static void gpio_init(void);
static void adc_init(void);

/* ---------------- Small helpers ---------------- */
static void delay_us(uint32_t us)
{
    /* ~4 loops per microsecond at 16 MHz (generous) */
    volatile uint32_t n = us * 4U;
    while (n--) { __NOP(); }
}

/* ---------------- LCD ---------------- */
static void lcd_pulse(void)
{
    HAL_GPIO_WritePin(LCD_PORT, LCD_E, GPIO_PIN_SET);
    delay_us(10);
    HAL_GPIO_WritePin(LCD_PORT, LCD_E, GPIO_PIN_RESET);
    delay_us(100);
}

static void lcd_nibble(uint8_t n)
{
    HAL_GPIO_WritePin(LCD_PORT, LCD_D4, (n & 0x01U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LCD_PORT, LCD_D5, (n & 0x02U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LCD_PORT, LCD_D6, (n & 0x04U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LCD_PORT, LCD_D7, (n & 0x08U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    lcd_pulse();
}

static void lcd_cmd(uint8_t c)
{
    HAL_GPIO_WritePin(LCD_PORT, LCD_RS, GPIO_PIN_RESET);
    lcd_nibble((uint8_t)(c >> 4));
    lcd_nibble((uint8_t)(c & 0x0FU));
    if (c <= 0x03U) HAL_Delay(2);          /* clear / home need ~1.6 ms */
}

static void lcd_data(uint8_t d)
{
    HAL_GPIO_WritePin(LCD_PORT, LCD_RS, GPIO_PIN_SET);
    lcd_nibble((uint8_t)(d >> 4));
    lcd_nibble((uint8_t)(d & 0x0FU));
}

static void lcd_init(void)
{
    HAL_Delay(50);
    HAL_GPIO_WritePin(LCD_PORT, LCD_RS, GPIO_PIN_RESET);
    lcd_nibble(0x03); HAL_Delay(5);
    lcd_nibble(0x03); HAL_Delay(1);
    lcd_nibble(0x03); HAL_Delay(1);
    lcd_nibble(0x02); HAL_Delay(1);        /* 4-bit mode */
    lcd_cmd(0x28);                         /* 4-bit, 2 lines, 5x8 */
    lcd_cmd(0x0C);                         /* display on, cursor off */
    lcd_cmd(0x06);                         /* entry mode: increment */
    lcd_cmd(0x01);                         /* clear */
}

static void lcd_print(uint8_t row, const char *s)
{
    uint8_t i = 0;
    lcd_cmd(row == 0U ? 0x80U : 0xC0U);
    while ((i < 16U) && (s[i] != '\0')) { lcd_data((uint8_t)s[i]); i++; }
    while (i < 16U) { lcd_data((uint8_t)' '); i++; }   /* erase old text */
}

/* ---------------- ADC ---------------- */
static void adc_init(void)
{
    __HAL_RCC_ADC1_CLK_ENABLE();

    hadc1.Instance = ADC1;
    hadc1.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV2;     /* 8 MHz */
    hadc1.Init.Resolution = ADC_RESOLUTION_12B;
    hadc1.Init.ScanConvMode = DISABLE;
    hadc1.Init.ContinuousConvMode = DISABLE;
    hadc1.Init.DiscontinuousConvMode = DISABLE;
    hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
    hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
    hadc1.Init.NbrOfConversion = 1;
    hadc1.Init.DMAContinuousRequests = DISABLE;
    hadc1.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
    if (HAL_ADC_Init(&hadc1) != HAL_OK) Error_Handler();

    /* longest sample time on all four inputs: the 47k divider and the LDR
     * are high-impedance sources */
    ADC_ChannelConfTypeDef cfg = {0};
    cfg.Rank = 1;
    cfg.SamplingTime = ADC_SAMPLETIME_480CYCLES;
    const uint32_t ch[4] = { CH_LM35, CH_LDR, CH_ACS, CH_PANEL };
    for (uint32_t i = 0; i < 4U; i++)
    {
        cfg.Channel = ch[i];
        if (HAL_ADC_ConfigChannel(&hadc1, &cfg) != HAL_OK) Error_Handler();
    }

    /* power the ADC up once and leave it on */
    ADC1->CR2 |= ADC_CR2_ADON;
    HAL_Delay(2);                                   /* > tSTAB (3 us) */
}

/* One software-started regular conversion (RM0368, 11.3.4) */
static uint16_t adc_read_raw(uint32_t channel)
{
    uint32_t t0;

    ADC1->SQR1 = 0;                                  /* 1 conversion      */
    ADC1->SQR3 = channel & 0x1FU;                    /* rank 1 = channel  */
    ADC1->SR = 0;                                    /* clear EOC/OVR     */
    ADC1->CR2 |= ADC_CR2_SWSTART;                    /* start conversion  */

    t0 = HAL_GetTick();
    while ((ADC1->SR & ADC_SR_EOC) == 0U)
    {
        if ((HAL_GetTick() - t0) > 20U) { adc_fault = 1; return 0; }
    }
    return (uint16_t)(ADC1->DR & 0x0FFFU);           /* read clears EOC   */
}

/* average of ADC_SAMPLES conversions, returned as volts at the pin */
static float adc_read_volts(uint32_t channel)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < ADC_SAMPLES; i++) sum += adc_read_raw(channel);
    return ((float)sum / (float)ADC_SAMPLES) * ADC_VREF_V / ADC_FULL_SCALE;
}

/* ---------------- GPIO ---------------- */
static void gpio_init(void)
{
    GPIO_InitTypeDef g = {0};
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    /* PA1, PA3, PA4, PA5 = analog inputs */
    g.Pin = GPIO_PIN_1 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5;
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &g);

    /* LCD: PB0, PB1, PB4..PB7 = push-pull outputs
     * (PB4 is NJTRST after reset; this turns it into a normal GPIO,
     *  SWD on PA13/PA14 still works) */
    HAL_GPIO_WritePin(LCD_PORT, LCD_ALL, GPIO_PIN_RESET);
    g.Pin = LCD_ALL;
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LCD_PORT, &g);
}

/* print a value with a fixed number of decimals, no float printf */
static void fmt_fixed(char *out, size_t len, const char *pre, float x,
                      uint32_t scale, const char *post)
{
    int neg = (x < 0.0f);
    uint32_t v = (uint32_t)((neg ? -x : x) * (float)scale + 0.5f);
    if (scale == 1U)
        snprintf(out, len, "%s%s%lu%s", pre, neg ? "-" : "", (unsigned long)v, post);
    else if (scale == 10U)
        snprintf(out, len, "%s%s%lu.%01lu%s", pre, neg ? "-" : "",
                 (unsigned long)(v / 10U), (unsigned long)(v % 10U), post);
    else
        snprintf(out, len, "%s%s%lu.%02lu%s", pre, neg ? "-" : "",
                 (unsigned long)(v / 100U), (unsigned long)(v % 100U), post);
}

/* ---------------- main ---------------- */
int main(void)
{
    char a[12], b[12], line[24];
    uint8_t page = 0, tick = 0;

    HAL_Init();
    SystemClock_Config();
    adc_init();
    gpio_init();         /* final pin setup after any ADC MSP init */
    lcd_init();

    lcd_print(0, "Solar Monitor");
    lcd_print(1, "STM32F401 ready");
    HAL_Delay(1000);

    while (1)
    {
        /* --- read sensors (volts at the MCU pins) --- */
        float v_lm35 = adc_read_volts(CH_LM35);
        float v_ldr  = adc_read_volts(CH_LDR);
        float v_pan  = adc_read_volts(CH_PANEL);
        float v_acs  = adc_read_volts(CH_ACS);

        /* --- convert to physical units --- */
        float temp_c   = v_lm35 / LM35_V_PER_C;
        float light_pc = (v_ldr / ADC_VREF_V) * 100.0f;
#if LDR_INVERT
        light_pc = 100.0f - light_pc;
#endif
        if (light_pc < 0.0f) light_pc = 0.0f;
        if (light_pc > 100.0f) light_pc = 100.0f;

        float panel_v  = v_pan * PANEL_GAIN;
        float vio      = v_acs * ACS_GAIN;              /* ACS712 VIOUT */
        float cur_a    = (vio - ACS_ZERO_V) / ACS_SENS_V_PER_A;
        if ((cur_a > -ACS_DEADBAND_A) && (cur_a < ACS_DEADBAND_A)) cur_a = 0.0f;
        float power_w  = panel_v * cur_a;

#if ADC_DEBUG_SCREEN
        snprintf(line, sizeof(line), "%4u %4u",
                 adc_read_raw(CH_LM35), adc_read_raw(CH_LDR));
        lcd_print(0, line);
        snprintf(line, sizeof(line), "%4u %4u F%u",
                 adc_read_raw(CH_ACS), adc_read_raw(CH_PANEL),
                 (unsigned)adc_fault);
        lcd_print(1, line);
        (void)a; (void)b; (void)power_w; (void)temp_c; (void)light_pc;
        HAL_Delay(UPDATE_MS);             /* time between screen updates */
        continue;
#endif
        if (adc_fault)
        {
            lcd_print(0, "ADC ERROR");
            lcd_print(1, "check VDDA/clock");
        }
        else if (page == 0U)
        {
            fmt_fixed(a, sizeof(a), "V:", panel_v, 10U, "V");
            fmt_fixed(b, sizeof(b), "I:", cur_a, 100U, "A");
            snprintf(line, sizeof(line), "%-7s %s", a, b);
            lcd_print(0, line);
            fmt_fixed(line, sizeof(line), "P:", power_w, 100U, " W");
            lcd_print(1, line);
        }
        else
        {
            fmt_fixed(line, sizeof(line), "Temp: ", temp_c, 10U, " C");
            lcd_print(0, line);
            fmt_fixed(line, sizeof(line), "Light: ", light_pc, 1U, " %");
            lcd_print(1, line);
        }

        HAL_Delay(UPDATE_MS);             /* time between screen updates */
        if (++tick >= (PAGE_MS / UPDATE_MS))   /* switch page every PAGE_MS */
        {
            tick = 0;
            page ^= 1U;
        }
    }
}

/* HSI 16 MHz, no PLL; ADC clock = PCLK2 / 2 = 8 MHz (max 36 MHz) */
void SystemClock_Config(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE2);

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState = RCC_PLL_NONE;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK) Error_Handler();

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0) != HAL_OK) Error_Handler();
}

void Error_Handler(void)
{
    __disable_irq();
    while (1) { }
}
