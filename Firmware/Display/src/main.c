/*
 * STM32L452RCT6 Scoreboard Display - CAN node (protocol v2) + USB command line
 *
 * CAN path (see ../../CAN_PROTOCOL.md and ../../common/scoreboard_proto.h):
 *   - At power-up the board announces its unique ID until the controller
 *     assigns it a node number (1-4 = controller connector S1-S4).
 *   - The controller broadcasts a complete snapshot (team names, scores,
 *     period, error code, flags) as BEGIN + BODY + COMMIT frames. The board
 *     applies it atomically only when all three frames arrived and the CRC
 *     matches, then sends an application ACK if its node was addressed. A
 *     repeated sequence number is re-ACKed without redrawing.
 *   - A snapshot with an error code shows "ERR" on the home name digits and
 *     the 3-digit code on the away name digits (scores and period dark).
 *   - Stale data (SB_FLAG_STALE) is shown dimmed.
 *   - Watchdog: no valid snapshot/heartbeat for 15 s -> the board shows
 *     ERR 330 on its own until the controller is heard again.
 *
 * Bench options in config.h: RANDOM_TEST_ENABLED redraws the display with random
 * characters at 1 Hz on this board alone; USB_CLI_ENABLED starts a USB virtual
 * COM port command line (cli.c). USB is off because it does not work on the
 * current boards.
 *
 * Pin map for the 2026-09-23 schematic (see HW_Docs; I2C map hardware-verified
 * 2026-08-27):
 *   I2C1 PB8/PB9    home:  name 0x6F, 0x62, 0x6C   score 0x60
 *   I2C2 PB10/PB11  away:  name 0x6F, 0x62, 0x6C   score 0x60
 *   I2C4 PC0/PC1 (AF2)  period: 0x60, reset PA2
 *   CAN1 PB12=RX PB13=TX (AF10), 500 kbit/s
 *   Status LEDs (active high): MCU PA5, CAN RX PC4, CAN TX PC5
 *   Away-score reset is PB1 (it was PB14 on the 2026-08-26 board)
 *
 * All TLC59116 RESET GPIOs are driven high so nothing sits in reset.
 * Clock is HSI16. The 16 MHz active oscillator on PH0-OSC_IN is valid on this
 * board revision but not used (USB, when enabled, uses HSI48 trimmed by the CRS).
 */

#include "stm32l4xx_hal.h"
#include "config.h"
#include "display.h"
#include "font.h"
#include "cli.h"
#include "scoreboard_proto.h"

#include <stdio.h>
#include <string.h>

#define FW_VERSION 2u

/* ===================================================================== */
/* TLC59116                                                               */
/* ===================================================================== */
#define TLC_MODE1     0x00u
#define TLC_MODE2     0x01u
#define TLC_PWM0      0x02u
#define TLC_GRPPWM    0x12u
#define TLC_LEDOUT0   0x14u
#define TLC_IREF      0x1Cu
#define TLC_AI_ALL    0x80u   /* control-byte flag: auto-increment all registers   */
#define TLC_LDR_GRP   0x03u   /* LEDOUT 2-bit field: on, individual + group dimming */

#define BRIGHT_FULL   0xFFu
#define BRIGHT_STALE  0x30u   /* ~19 % for stale data */

static I2C_HandleTypeDef hi2c1;   /* home side */
static I2C_HandleTypeDef hi2c2;   /* away side */
static I2C_HandleTypeDef hi2c4;   /* period display */
static CAN_HandleTypeDef hcan1;

typedef struct { I2C_HandleTypeDef *bus; uint8_t addr; } tlc_dev_t;

/* driver_index order must match CAN_PROTOCOL.md exactly */
static const tlc_dev_t DRIVER[] = {
    { &hi2c1, 0x6Fu },   /* 0: home name digit 1 */
    { &hi2c1, 0x62u },   /* 1: home name digit 2 */
    { &hi2c1, 0x6Cu },   /* 2: home name digit 3 */
    { &hi2c1, 0x60u },   /* 3: home score module */
    { &hi2c2, 0x6Fu },   /* 4: away name digit 1 */
    { &hi2c2, 0x62u },   /* 5: away name digit 2 */
    { &hi2c2, 0x6Cu },   /* 6: away name digit 3 */
    { &hi2c2, 0x60u },   /* 7: away score module */
    { &hi2c4, 0x60u },   /* 8: period */
};
#define DRIVER_N (sizeof(DRIVER) / sizeof(DRIVER[0]))

static uint16_t driver_faults;         /* bit i = driver i failed its last I2C write */
static uint8_t group_pwm = BRIGHT_FULL;

/* ===================================================================== */
/* TLC59116 helpers                                                       */
/* ===================================================================== */
static int tlc_reg(I2C_HandleTypeDef *bus, uint8_t addr, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return HAL_I2C_Master_Transmit(bus, (uint16_t)(addr << 1), buf, 2u, 10u) == HAL_OK;
}

static int tlc_init(I2C_HandleTypeDef *bus, uint8_t addr)
{
    uint8_t pwm[18];
    int ok;

    ok = tlc_reg(bus, addr, TLC_MODE1, 0x00u);   /* oscillator on, ALLCALL off */
    HAL_Delay(1);                                /* >= 500 us oscillator start-up */
    ok &= tlc_reg(bus, addr, TLC_MODE2, 0x00u);  /* DMBLNK = 0: group dimming */

    /* PWM0..PWM15 full, then GRPPWM = current brightness */
    pwm[0] = TLC_AI_ALL | TLC_PWM0;
    memset(&pwm[1], 0xFF, 16);
    pwm[17] = group_pwm;
    ok &= HAL_I2C_Master_Transmit(bus, (uint16_t)(addr << 1), pwm, sizeof(pwm), 10u) == HAL_OK;

    ok &= tlc_reg(bus, addr, TLC_IREF, 0xFFu);   /* ~4 mA per segment (4.7k REXT) */
    return ok;
}

/* Set all 16 channels in one auto-incrementing write (LEDOUT0..LEDOUT3).
 * bit c of mask == 1 -> channel c on. */
static int tlc_show(I2C_HandleTypeDef *bus, uint8_t addr, uint16_t mask)
{
    uint8_t buf[5];
    buf[0] = TLC_AI_ALL | TLC_LEDOUT0;
    buf[1] = buf[2] = buf[3] = buf[4] = 0u;
    for (uint8_t c = 0; c < 16u; c++)
        if (mask & (1u << c))
            buf[1 + (c >> 2)] |= (uint8_t)(TLC_LDR_GRP << ((c & 3u) * 2u));
    return HAL_I2C_Master_Transmit(bus, (uint16_t)(addr << 1), buf, sizeof(buf), 10u) == HAL_OK;
}

/* ===================================================================== */
/* Clock, reset, I2C bring-up                                             */
/* ===================================================================== */
static void clock_init(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    osc.OscillatorType      = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState            = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState        = RCC_PLL_NONE;
#if USB_CLI_ENABLED || RANDOM_TEST_ENABLED
    osc.OscillatorType     |= RCC_OSCILLATORTYPE_HSI48;
    osc.HSI48State          = RCC_HSI48_ON;      /* 48 MHz clock for USB / RNG, no crystal needed */
#endif
    HAL_RCC_OscConfig(&osc);

    clk.ClockType      = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                         RCC_CLOCKTYPE_PCLK1  | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource   = RCC_SYSCLKSOURCE_HSI;   /* 16 MHz */
    clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;          /* PCLK1 = 16 MHz, feeds CAN */
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0);

#if USB_CLI_ENABLED || RANDOM_TEST_ENABLED
    /* USB and the RNG both take their 48 MHz clock from HSI48. */
    RCC_PeriphCLKInitTypeDef pclk = {0};
#if USB_CLI_ENABLED
    pclk.PeriphClockSelection |= RCC_PERIPHCLK_USB;
    pclk.UsbClockSelection     = RCC_USBCLKSOURCE_HSI48;
#endif
#if RANDOM_TEST_ENABLED
    pclk.PeriphClockSelection |= RCC_PERIPHCLK_RNG;
    pclk.RngClockSelection     = RCC_RNGCLKSOURCE_HSI48;
#endif
    HAL_RCCEx_PeriphCLKConfig(&pclk);
#endif

#if USB_CLI_ENABLED
    /* USB's HSI48 is trimmed against the host's USB SOF by the CRS. */
    RCC_CRSInitTypeDef crs = {0};
    __HAL_RCC_CRS_CLK_ENABLE();
    crs.Prescaler             = RCC_CRS_SYNC_DIV1;
    crs.Source                = RCC_CRS_SYNC_SOURCE_USB;
    crs.Polarity              = RCC_CRS_SYNC_POLARITY_RISING;
    crs.ReloadValue           = 47999u;          /* 48 MHz / 1 kHz SOF - 1 */
    crs.ErrorLimitValue       = RCC_CRS_ERRORLIMIT_DEFAULT;
    crs.HSI48CalibrationValue = RCC_CRS_HSI48CALIBRATION_DEFAULT;
    HAL_RCCEx_CRSConfig(&crs);
#endif
}

/* Drive every TLC59116 RESET high (out of reset). */
static void reset_release_all(void)
{
    GPIO_InitTypeDef gpio = {0};
    const uint16_t pc_pins = GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13 |
                             GPIO_PIN_6  | GPIO_PIN_7;
    const uint16_t pb_pins = GPIO_PIN_1 | GPIO_PIN_15;   /* RESET_CH7 = PB1, RESET_CH4 = PB15 */
    const uint16_t pa_pins = GPIO_PIN_2;                 /* RESET_CH8 = PA2 (period) */

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();

    HAL_GPIO_WritePin(GPIOC, pc_pins, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOB, pb_pins, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOA, pa_pins, GPIO_PIN_SET);

    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    gpio.Pin = pc_pins;
    HAL_GPIO_Init(GPIOC, &gpio);
    gpio.Pin = pb_pins;
    HAL_GPIO_Init(GPIOB, &gpio);
    gpio.Pin = pa_pins;
    HAL_GPIO_Init(GPIOA, &gpio);

    HAL_Delay(1);
}

static void i2c_init_one(I2C_HandleTypeDef *h, I2C_TypeDef *inst)
{
    h->Instance              = inst;
    h->Init.Timing           = 0x30420F13u; /* 100 kHz std mode, 16 MHz I2CCLK */
    h->Init.OwnAddress1      = 0;
    h->Init.AddressingMode   = I2C_ADDRESSINGMODE_7BIT;
    h->Init.DualAddressMode  = I2C_DUALADDRESS_DISABLE;
    h->Init.OwnAddress2      = 0;
    h->Init.OwnAddress2Masks = I2C_OA2_NOMASK;
    h->Init.GeneralCallMode  = I2C_GENERALCALL_DISABLE;
    h->Init.NoStretchMode    = I2C_NOSTRETCH_DISABLE;
    HAL_I2C_Init(h);
}

void HAL_I2C_MspInit(I2C_HandleTypeDef *h)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();
    gpio.Mode  = GPIO_MODE_AF_OD;
    gpio.Pull  = GPIO_NOPULL;                 /* external 4.7k pull-ups fitted */
    gpio.Speed = GPIO_SPEED_FREQ_LOW;

    if (h->Instance == I2C1) {
        gpio.Pin       = GPIO_PIN_8 | GPIO_PIN_9;
        gpio.Alternate = GPIO_AF4_I2C1;
        HAL_GPIO_Init(GPIOB, &gpio);
        __HAL_RCC_I2C1_CLK_ENABLE();
    } else if (h->Instance == I2C2) {
        gpio.Pin       = GPIO_PIN_10 | GPIO_PIN_11;
        gpio.Alternate = GPIO_AF4_I2C2;
        HAL_GPIO_Init(GPIOB, &gpio);
        __HAL_RCC_I2C2_CLK_ENABLE();
    } else if (h->Instance == I2C4) {
        __HAL_RCC_GPIOC_CLK_ENABLE();
        gpio.Pin       = GPIO_PIN_0 | GPIO_PIN_1;
        gpio.Alternate = GPIO_AF2_I2C4;
        HAL_GPIO_Init(GPIOC, &gpio);
        __HAL_RCC_I2C4_CLK_ENABLE();
    }
}

/* ===================================================================== */
/* Status LEDs: MCU PA5, CAN RX PC4, CAN TX PC5 (active high)             */
/* ===================================================================== */
#define LED_PULSE_MS 30u

static uint32_t rx_led_until, tx_led_until;

static void leds_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    gpio.Pin = GPIO_PIN_5;
    HAL_GPIO_Init(GPIOA, &gpio);
    gpio.Pin = GPIO_PIN_4 | GPIO_PIN_5;
    HAL_GPIO_Init(GPIOC, &gpio);
}

/* MCU LED: 1 Hz once the controller has assigned a node, 4 Hz before that. */
static void leds_tick(uint8_t assigned)
{
    uint32_t now = HAL_GetTick();
    uint32_t half = assigned ? 500u : 125u;

    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, ((now / half) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_4, (int32_t)(rx_led_until - now) > 0 ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_5, (int32_t)(tx_led_until - now) > 0 ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

/* ===================================================================== */
/* CAN bring-up                                                           */
/* PB12 = CAN1_RX, PB13 = CAN1_TX, AF10. 500 kbit/s at 16 MHz PCLK1:      */
/* prescaler=2, BS1=13TQ, BS2=2TQ, SJW=1TQ -> 8 MHz / 16 TQ = 500 kHz.    */
/* Received frames are copied into a ring buffer from the RX interrupt so */
/* a burst of snapshot frames is never lost while the I2C bus is busy.    */
/* ===================================================================== */
#define RX_RING 32u

static uint32_t uid;                  /* hash of the STM32 96-bit unique ID */
static uint8_t node_id;               /* 0 = not assigned yet */
static uint8_t node_session;
static uint32_t last_valid_ms;        /* last valid snapshot or heartbeat */
static uint8_t watchdog_tripped;      /* 0, or (local error code - 300) being shown */

typedef struct { uint16_t id; uint8_t len; uint8_t data[8]; } can_rx_t;

static can_rx_t rx_ring[RX_RING];
static volatile uint8_t rx_head, rx_tail;
static volatile uint32_t rx_count, rx_dropped;
static uint32_t tx_count, tx_fail;

void HAL_CAN_MspInit(CAN_HandleTypeDef *hcan)
{
    GPIO_InitTypeDef gpio = {0};

    (void)hcan;
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_CAN1_CLK_ENABLE();

    gpio.Pin       = GPIO_PIN_12 | GPIO_PIN_13;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_HIGH;
    gpio.Alternate = GPIO_AF10_CAN1;   /* PB12/PB13 are AF10; AF9 there is TSC */
    HAL_GPIO_Init(GPIOB, &gpio);

    HAL_NVIC_SetPriority(CAN1_RX0_IRQn, 1, 0);
    HAL_NVIC_EnableIRQ(CAN1_RX0_IRQn);
}

static void can_init(void)
{
    CAN_FilterTypeDef filter = {0};

    hcan1.Instance                  = CAN1;
    hcan1.Init.Prescaler            = 2;
    hcan1.Init.Mode                 = CAN_MODE_NORMAL;
    hcan1.Init.SyncJumpWidth        = CAN_SJW_1TQ;
    hcan1.Init.TimeSeg1             = CAN_BS1_13TQ;
    hcan1.Init.TimeSeg2             = CAN_BS2_2TQ;
    hcan1.Init.TimeTriggeredMode    = DISABLE;
    hcan1.Init.AutoBusOff           = ENABLE;
    hcan1.Init.AutoWakeUp           = DISABLE;
    hcan1.Init.AutoRetransmission   = ENABLE;
    hcan1.Init.ReceiveFifoLocked    = DISABLE;
    hcan1.Init.TransmitFifoPriority = ENABLE;   /* send in request order */
    HAL_CAN_Init(&hcan1);

    /* Accept only standard-ID data frames 0x100-0x13F (controller -> display);
     * the other boards' replies (0x180+) are not needed here. */
    filter.FilterActivation     = CAN_FILTER_ENABLE;
    filter.FilterBank           = 0;
    filter.FilterMode           = CAN_FILTERMODE_IDMASK;
    filter.FilterScale          = CAN_FILTERSCALE_32BIT;
    filter.FilterIdHigh         = (uint32_t)(0x100u << 5);
    filter.FilterIdLow          = 0x0000u;
    filter.FilterMaskIdHigh     = (uint32_t)(0x7C0u << 5);
    filter.FilterMaskIdLow      = 0x0006u;      /* IDE = 0, RTR = 0 */
    filter.FilterFIFOAssignment = CAN_RX_FIFO0;
    filter.SlaveStartFilterBank = 14;
    HAL_CAN_ConfigFilter(&hcan1, &filter);

    HAL_CAN_ActivateNotification(&hcan1, CAN_IT_RX_FIFO0_MSG_PENDING);
    HAL_CAN_Start(&hcan1);
}

void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *h)
{
    CAN_RxHeaderTypeDef hdr;
    uint8_t d[8];

    while (HAL_CAN_GetRxFifoFillLevel(h, CAN_RX_FIFO0) > 0) {
        if (HAL_CAN_GetRxMessage(h, CAN_RX_FIFO0, &hdr, d) != HAL_OK)
            break;
        if (hdr.IDE != CAN_ID_STD || hdr.RTR != CAN_RTR_DATA)
            continue;
        uint8_t next = (uint8_t)((rx_head + 1u) % RX_RING);
        if (next == rx_tail) {
            rx_dropped++;                       /* ring full: drop */
            continue;
        }
        rx_count++;
        rx_ring[rx_head].id = (uint16_t)hdr.StdId;
        rx_ring[rx_head].len = (uint8_t)(hdr.DLC > 8u ? 8u : hdr.DLC);
        memcpy(rx_ring[rx_head].data, d, 8);
        rx_head = next;
    }
}

void CAN1_RX0_IRQHandler(void)
{
    HAL_CAN_IRQHandler(&hcan1);
}

static void can_send(uint32_t id, const uint8_t *data, uint8_t len)
{
    CAN_TxHeaderTypeDef h = {0};
    uint32_t mailbox;

    h.StdId = id;
    h.IDE   = CAN_ID_STD;
    h.RTR   = CAN_RTR_DATA;
    h.DLC   = len;
    /* Frames nobody acknowledged (e.g. controller not listening yet) would sit
     * in the mailboxes retrying forever: drop them to make room. */
    if (HAL_CAN_GetTxMailboxesFreeLevel(&hcan1) == 0u)
        HAL_CAN_AbortTxRequest(&hcan1, CAN_TX_MAILBOX0 | CAN_TX_MAILBOX1 | CAN_TX_MAILBOX2);
    if (HAL_CAN_AddTxMessage(&hcan1, &h, (uint8_t *)data, &mailbox) == HAL_OK) {
        tx_led_until = HAL_GetTick() + LED_PULSE_MS;
        tx_count++;
    } else {
        tx_fail++;
    }
}

/* HAL_CAN_Start() gives up after 10 ms if the bus is not idle (it needs 11
 * recessive bits) and leaves the handle in HAL_CAN_STATE_ERROR, which blocks
 * every later transmit. The hardware keeps trying to sync on its own, so
 * once it has left init mode, put the handle back in the running state. */
static uint8_t can_synced(void)
{
    if (hcan1.State == HAL_CAN_STATE_LISTENING)
        return 1;
    if ((CAN1->MCR & CAN_MCR_INRQ) == 0u && (CAN1->MSR & CAN_MSR_INAK) == 0u) {
        hcan1.ErrorCode = HAL_CAN_ERROR_NONE;
        hcan1.State = HAL_CAN_STATE_LISTENING;
        return 1;
    }
    return 0;
}

/* CAN diagnostics for the USB command line ("can"). */
void can_debug_text(char *buf, unsigned len)
{
    uint32_t esr = CAN1->ESR, msr = CAN1->MSR;
    uint32_t idr = GPIOB->IDR;
    static const char *const LEC[8] = {"none", "stuff", "form", "ack", "bit-recessive", "bit-dominant", "crc", "sw"};

    snprintf(buf, len,
             "node %u (session %u) uid %08lX\r\n"
             "bxCAN %s, MSR 0x%03lX ESR 0x%08lX: TEC %lu REC %lu last error %s%s%s%s\r\n"
             "pins: PB12 CAN_RX=%lu (0 = dominant) PB13 CAN_TX=%lu\r\n"
             "frames rx %lu (dropped %lu) tx %lu (failed %lu), last valid snapshot %lu ms ago%s\r\n"
             "LED drivers failing: 0x%03X\r\n",
             (unsigned)node_id, (unsigned)node_session, (unsigned long)uid,
             (msr & CAN_MSR_INAK) ? "NOT SYNCED (init mode, waiting for 11 recessive bits)" : "running",
             (unsigned long)msr, (unsigned long)esr, (unsigned long)((esr >> 16) & 0xFFu),
             (unsigned long)(esr >> 24), LEC[(esr >> 4) & 7u], (esr & CAN_ESR_BOFF) ? " BUS-OFF" : "",
             (esr & CAN_ESR_EPVF) ? " error-passive" : "", (esr & CAN_ESR_EWGF) ? " warning" : "",
             (unsigned long)((idr >> 12) & 1u), (unsigned long)((idr >> 13) & 1u), (unsigned long)rx_count,
             (unsigned long)rx_dropped, (unsigned long)tx_count, (unsigned long)tx_fail,
             (unsigned long)(HAL_GetTick() - last_valid_ms), watchdog_tripped ? " (watchdog tripped)" : "",
             (unsigned)driver_faults);
}

/* ===================================================================== */
/* Display state, shared by the CAN and USB command paths                 */
/* ===================================================================== */
static uint16_t shadow[DISPLAY_DRIVER_COUNT];

void display_write(uint8_t driver, uint16_t mask)
{
    if (driver >= DRIVER_N)
        return;
    shadow[driver] = mask;

    /* A failed driver costs ~50 ms of I2C timeouts per attempt, which would
     * delay CAN ACKs; driver_retry_tick() brings it back in the background. */
    if (driver_faults & (1u << driver))
        return;
    const tlc_dev_t *d = &DRIVER[driver];
    if (!tlc_show(d->bus, d->addr, mask))
        driver_faults |= (uint16_t)(1u << driver);
}

/* Retry one failed driver per second: re-init it and redraw its last mask. */
static void driver_retry_tick(void)
{
    static uint32_t next_ms;
    static uint8_t next_drv;
    uint32_t now = HAL_GetTick();

    if (!driver_faults || (int32_t)(now - next_ms) < 0)
        return;
    next_ms = now + 1000u;
    for (uint8_t n = 0; n < DRIVER_N; n++) {
        uint8_t i = (uint8_t)((next_drv + n) % DRIVER_N);
        if (driver_faults & (1u << i)) {
            const tlc_dev_t *d = &DRIVER[i];
            if (tlc_init(d->bus, d->addr) && tlc_show(d->bus, d->addr, shadow[i]))
                driver_faults &= (uint16_t)~(1u << i);
            next_drv = (uint8_t)((i + 1u) % DRIVER_N);
            return;
        }
    }
}

uint16_t display_get(uint8_t driver)
{
    return (driver < DRIVER_N) ? shadow[driver] : 0u;
}

void display_blank_all(void)
{
    for (uint8_t i = 0; i < DRIVER_N; i++)
        display_write(i, 0x0000u);
}

static void set_brightness(uint8_t level)
{
    if (level == group_pwm)
        return;
    group_pwm = level;
    for (uint8_t i = 0; i < DRIVER_N; i++)   /* a failed driver gets group_pwm on its re-init */
        if (!(driver_faults & (1u << i)) && !tlc_reg(DRIVER[i].bus, DRIVER[i].addr, TLC_GRPPWM, level))
            driver_faults |= (uint16_t)(1u << i);
}

/* ===================================================================== */
/* Snapshot rendering                                                     */
/* ===================================================================== */
typedef struct {
    uint32_t game_id;
    char home[3];
    char away[3];
    uint8_t home_score;
    uint8_t away_score;
    char period;
    uint16_t error;
    uint8_t flags;
} snapshot_t;

static void render(const snapshot_t *s)
{
    uint16_t m[DISPLAY_DRIVER_COUNT];

    if (s->error) {
        uint16_t code = (uint16_t)(s->error % 1000u);
        m[0] = font_name_glyph('E');
        m[1] = font_name_glyph('R');
        m[2] = font_name_glyph('R');
        m[4] = font_name_glyph((char)('0' + code / 100u));
        m[5] = font_name_glyph((char)('0' + (code / 10u) % 10u));
        m[6] = font_name_glyph((char)('0' + code % 10u));
        m[3] = m[7] = m[8] = 0;
    } else {
        for (uint8_t i = 0; i < 3u; i++) {
            m[i]     = font_name_glyph(s->home[i]);
            m[4 + i] = font_name_glyph(s->away[i]);
        }
        m[3] = (s->home_score == SB_SCORE_BLANK) ? 0u : font_score_mask(s->home_score);
        m[7] = (s->away_score == SB_SCORE_BLANK) ? 0u : font_score_mask(s->away_score);
        m[8] = font_period_char(s->period);
    }

    set_brightness((!s->error && (s->flags & SB_FLAG_STALE)) ? BRIGHT_STALE : BRIGHT_FULL);
    for (uint8_t i = 0; i < DRIVER_N; i++)
        display_write(i, m[i]);
}

/* ===================================================================== */
/* CAN protocol v2                                                        */
/* ===================================================================== */
static uint32_t next_announce_ms;

static uint8_t txn_begin[8], txn_body[8];
static uint8_t have_begin, have_body;

static snapshot_t applied;
static uint8_t applied_valid, applied_session;
static uint16_t applied_seq;

static uint32_t uid_hash(void)
{
    uint32_t w[3] = { HAL_GetUIDw0(), HAL_GetUIDw1(), HAL_GetUIDw2() };
    const uint8_t *p = (const uint8_t *)w;
    uint32_t h = 2166136261u;                   /* FNV-1a */

    for (unsigned i = 0; i < sizeof(w); i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static void put_u32(uint8_t *d, uint32_t v)
{
    d[0] = (uint8_t)v;
    d[1] = (uint8_t)(v >> 8);
    d[2] = (uint8_t)(v >> 16);
    d[3] = (uint8_t)(v >> 24);
}

static void send_announce(void)
{
    uint8_t d[8];

    put_u32(d, uid);
    d[4] = (uint8_t)driver_faults;
    d[5] = (uint8_t)(driver_faults >> 8);
    d[6] = FW_VERSION;
    d[7] = 0;
    can_send(SB_ID_ANNOUNCE_BASE | (uid & 0x3Fu), d, 8);
}

static void send_hello(void)
{
    uint8_t d[8];

    d[0] = SB_NODE_MSG_HELLO;
    put_u32(&d[1], uid);
    d[5] = (uint8_t)driver_faults;
    d[6] = (uint8_t)(driver_faults >> 8);
    d[7] = FW_VERSION;
    can_send(SB_ID_NODE_BASE + node_id, d, 8);
}

static void send_ack(uint8_t session, uint16_t seq, uint8_t result)
{
    uint8_t d[8];

    d[0] = SB_NODE_MSG_ACK;
    d[1] = session;
    d[2] = (uint8_t)seq;
    d[3] = (uint8_t)(seq >> 8);
    d[4] = result;
    d[5] = (uint8_t)driver_faults;
    d[6] = (uint8_t)(driver_faults >> 8);
    d[7] = FW_VERSION;
    can_send(SB_ID_NODE_BASE + node_id, d, 8);
}

static void unassign(void)
{
    node_id = 0;
    next_announce_ms = HAL_GetTick() + (uid % 50u);   /* spread out simultaneous announces */
}

static void on_commit(const uint8_t *c)
{
    uint8_t session = c[0];
    uint16_t seq = (uint16_t)(c[1] | (c[2] << 8));
    uint8_t result = SB_ACK_REJECTED;
    uint8_t redraw = 0;

    if (node_id && session != node_session)
        unassign();                             /* controller restarted: get a new node */

    if (have_begin && have_body && txn_begin[0] == c[0] && txn_begin[1] == c[1] && txn_begin[2] == c[2]) {
        uint8_t crc = sb_crc8(txn_begin, 8, 0);
        crc = sb_crc8(txn_body, 8, crc);
        crc = sb_crc8(c, 7, crc);
        if (crc == c[7]) {
            if (applied_valid && applied_session == session && applied_seq == seq) {
                result = SB_ACK_DUPLICATE;      /* re-ACK without replay */
                redraw = watchdog_tripped;      /* take ERR 330 back down */
            } else {
                applied.game_id    = txn_begin[3] | (txn_begin[4] << 8) | ((uint32_t)txn_begin[5] << 16) |
                                     ((uint32_t)txn_begin[6] << 24);
                applied.flags      = txn_begin[7];
                memcpy(applied.home, &txn_body[0], 3);
                memcpy(applied.away, &txn_body[3], 3);
                applied.home_score = txn_body[6];
                applied.away_score = txn_body[7];
                applied.period     = (char)c[3];
                applied.error      = (uint16_t)(c[4] | (c[5] << 8));
                applied_valid      = 1;
                applied_session    = session;
                applied_seq        = seq;
                redraw = 1;
                result = SB_ACK_APPLIED;
            }
            last_valid_ms = HAL_GetTick();
            watchdog_tripped = 0;
        }
    }
    have_begin = have_body = 0;

    /* ACK before drawing: the I2C writes can take long enough to miss the
     * controller's ACK deadline. */
    if (node_id && (c[6] & (1u << (node_id - 1u))))
        send_ack(session, seq, result);
    if (redraw)
        render(&applied);
}

static void can_process(void)
{
    while (rx_tail != rx_head) {
        const can_rx_t *f = &rx_ring[rx_tail];
        rx_led_until = HAL_GetTick() + LED_PULSE_MS;

        switch (f->id) {
        case SB_ID_SNAP_BEGIN:
            if (f->len == 8u) {
                memcpy(txn_begin, f->data, 8);
                have_begin = 1;
                have_body = 0;
            }
            break;
        case SB_ID_SNAP_BODY:
            if (f->len == 8u && have_begin) {
                memcpy(txn_body, f->data, 8);
                have_body = 1;
            }
            break;
        case SB_ID_SNAP_COMMIT:
            if (f->len == 8u)
                on_commit(f->data);
            break;
        case SB_ID_PROBE:
            if (f->len >= 1u) {
                if (node_id && f->data[0] == node_session)
                    send_hello();
                else if (node_id)
                    unassign();                 /* assigned by an old session: announce */
            }
            break;
        case SB_ID_ASSIGN:
            if (f->len >= 6u) {
                uint32_t who = f->data[0] | (f->data[1] << 8) | ((uint32_t)f->data[2] << 16) |
                               ((uint32_t)f->data[3] << 24);
                if (who == uid && f->data[4] >= 1u && f->data[4] <= SB_MAX_NODES) {
                    node_id = f->data[4];
                    node_session = f->data[5];
                    send_hello();
                }
            }
            break;
        default:
            break;
        }
        rx_tail = (uint8_t)((rx_tail + 1u) % RX_RING);
    }
}

/* Unassigned: announce every ~300 ms (jittered by the unique ID). */
static void node_tick(void)
{
    uint32_t now = HAL_GetTick();

    if (node_id || (int32_t)(now - next_announce_ms) < 0 || !can_synced())
        return;
    send_announce();
    next_announce_ms = now + 300u + (uid % 97u);
}

#if !RANDOM_TEST_ENABLED
/* No valid snapshot or heartbeat for 15 s: show an error on this board.
 *   331 = the CAN controller cannot even sync (bus held dominant / transceiver)
 *   330 = the bus is fine but no controller data arrives */
static void watchdog_tick(void)
{
    if (HAL_GetTick() - last_valid_ms < SB_WATCHDOG_MS)
        return;
    uint8_t code = (uint8_t)((can_synced() ? SB_ERR_NO_CONTROLLER : SB_ERR_BUS_STUCK) - 300u);
    if (watchdog_tripped == code)
        return;
    snapshot_t s;
    memset(&s, 0, sizeof(s));
    s.error = (uint16_t)(300u + code);
    render(&s);
    watchdog_tripped = code;
}
#endif

#if RANDOM_TEST_ENABLED
/* ===================================================================== */
/* Bench self-test: random characters on the whole display                */
/* ===================================================================== */
static RNG_HandleTypeDef hrng;

void HAL_RNG_MspInit(RNG_HandleTypeDef *h)
{
    (void)h;
    __HAL_RCC_RNG_CLK_ENABLE();
}

static void random_init(void)
{
    hrng.Instance = RNG;
    HAL_RNG_Init(&hrng);
}

static uint32_t random32(void)
{
    static uint32_t fallback = 2463534242u;   /* xorshift32, only if the RNG errors out */
    uint32_t v;

    if (HAL_RNG_GenerateRandomNumber(&hrng, &v) != HAL_OK) {
        fallback ^= fallback << 13;
        fallback ^= fallback >> 17;
        fallback ^= fallback << 5;
        v = fallback;
    }
    return v;
}

static void random_step(void)
{
    static uint32_t last_ms;
    static uint8_t started;

    uint32_t now = HAL_GetTick();
    if (started && (now - last_ms) < RANDOM_TEST_PERIOD_MS)
        return;
    started = 1;
    last_ms = now;

    for (uint8_t i = 0; i < 3u; i++) {
        display_write(i,             font_name_glyph((char)('A' + random32() % 26u)));   /* home name */
        display_write((uint8_t)(4u + i), font_name_glyph((char)('A' + random32() % 26u))); /* away name */
    }
    display_write(3, font_score_mask((uint8_t)(random32() % 100u)));    /* home score */
    display_write(7, font_score_mask((uint8_t)(random32() % 100u)));    /* away score */
    display_write(8, font_period_mask((uint8_t)(random32() % 10u)));    /* period */
}
#endif

/* ===================================================================== */
/* main                                                                   */
/* ===================================================================== */
int main(void)
{
    HAL_Init();
    clock_init();
    reset_release_all();
    leds_init();

    i2c_init_one(&hi2c1, I2C1);
    i2c_init_one(&hi2c2, I2C2);
    i2c_init_one(&hi2c4, I2C4);
    for (unsigned i = 0; i < DRIVER_N; i++)
        if (!tlc_init(DRIVER[i].bus, DRIVER[i].addr))
            driver_faults |= (uint16_t)(1u << i);
    display_blank_all();

    uid = uid_hash();
    next_announce_ms = HAL_GetTick() + (uid % 50u);
    last_valid_ms = HAL_GetTick();
    can_init();
#if RANDOM_TEST_ENABLED
    random_init();
#endif
#if USB_CLI_ENABLED
    cli_init();
#endif

    for (;;) {
        can_process();
        node_tick();
#if RANDOM_TEST_ENABLED
        random_step();
#else
        watchdog_tick();
#endif
        driver_retry_tick();
#if USB_CLI_ENABLED
        cli_poll();
#endif
        leds_tick(node_id != 0u);
    }
}

void SysTick_Handler(void)
{
    HAL_IncTick();
}
