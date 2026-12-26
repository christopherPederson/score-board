/*
 * CDC interface: the USB library fills a receive ring buffer from interrupt
 * context; the main loop drains it and queues replies into a transmit ring that
 * is pumped out one packet at a time. Only the main loop touches the TX ring.
 */

#include "usbd_cdc_if.h"
#include "usbd_core.h"
#include "usbd_desc.h"
#include "usbd_cdc.h"

#define RX_RING_SIZE  256u
#define TX_RING_SIZE  1024u

USBD_HandleTypeDef hUsbDeviceFS;

static uint8_t rx_packet[CDC_DATA_FS_MAX_PACKET_SIZE];
static uint8_t tx_packet[CDC_DATA_FS_MAX_PACKET_SIZE];

static uint8_t rx_ring[RX_RING_SIZE];
static volatile uint16_t rx_head;   /* written by the USB interrupt */
static volatile uint16_t rx_tail;   /* written by the main loop */

static uint8_t tx_ring[TX_RING_SIZE];
static uint16_t tx_head;
static uint16_t tx_tail;

static volatile uint8_t dtr_asserted;
static volatile uint8_t dtr_event;

static USBD_CDC_LineCodingTypeDef linecoding = { 115200, 0x00, 0x00, 0x08 };

static int8_t cdc_init(void)
{
    USBD_CDC_SetTxBuffer(&hUsbDeviceFS, tx_packet, 0);
    USBD_CDC_SetRxBuffer(&hUsbDeviceFS, rx_packet);
    return (int8_t)USBD_OK;
}

static int8_t cdc_deinit(void)
{
    dtr_asserted = 0;
    return (int8_t)USBD_OK;
}

static int8_t cdc_control(uint8_t cmd, uint8_t *pbuf, uint16_t length)
{
    (void)length;

    switch (cmd) {
    case CDC_SET_LINE_CODING:
        linecoding.bitrate    = (uint32_t)(pbuf[0] | (pbuf[1] << 8) | (pbuf[2] << 16) | ((uint32_t)pbuf[3] << 24));
        linecoding.format     = pbuf[4];
        linecoding.paritytype = pbuf[5];
        linecoding.datatype   = pbuf[6];
        break;
    case CDC_GET_LINE_CODING:
        pbuf[0] = (uint8_t)(linecoding.bitrate);
        pbuf[1] = (uint8_t)(linecoding.bitrate >> 8);
        pbuf[2] = (uint8_t)(linecoding.bitrate >> 16);
        pbuf[3] = (uint8_t)(linecoding.bitrate >> 24);
        pbuf[4] = linecoding.format;
        pbuf[5] = linecoding.paritytype;
        pbuf[6] = linecoding.datatype;
        break;
    case CDC_SET_CONTROL_LINE_STATE: {
        /* Zero-length request: pbuf is the setup packet, wValue at bytes 2..3. */
        uint8_t dtr = pbuf[2] & 0x01u;
        if (dtr && !dtr_asserted)
            dtr_event = 1;
        dtr_asserted = dtr;
        break;
    }
    default:
        break;
    }
    return (int8_t)USBD_OK;
}

static int8_t cdc_receive(uint8_t *buf, uint32_t *len)
{
    for (uint32_t i = 0; i < *len; i++) {
        uint16_t next = (uint16_t)((rx_head + 1u) % RX_RING_SIZE);
        if (next == rx_tail)
            break;                       /* ring full: drop the rest */
        rx_ring[rx_head] = buf[i];
        rx_head = next;
    }
    USBD_CDC_SetRxBuffer(&hUsbDeviceFS, buf);
    USBD_CDC_ReceivePacket(&hUsbDeviceFS);
    return (int8_t)USBD_OK;
}

static int8_t cdc_transmit_cplt(uint8_t *buf, uint32_t *len, uint8_t epnum)
{
    (void)buf;
    (void)len;
    (void)epnum;
    return (int8_t)USBD_OK;
}

static USBD_CDC_ItfTypeDef cdc_fops = {
    cdc_init,
    cdc_deinit,
    cdc_control,
    cdc_receive,
    cdc_transmit_cplt,
};

int usb_cdc_init(void)
{
    if (USBD_Init(&hUsbDeviceFS, &FS_Desc, 0) != USBD_OK)
        return -1;
    if (USBD_RegisterClass(&hUsbDeviceFS, &USBD_CDC) != USBD_OK)
        return -1;
    if (USBD_CDC_RegisterInterface(&hUsbDeviceFS, &cdc_fops) != USBD_OK)
        return -1;
    if (USBD_Start(&hUsbDeviceFS) != USBD_OK)
        return -1;
    return 0;
}

int usb_cdc_getc(void)
{
    if (rx_tail == rx_head)
        return -1;
    uint8_t c = rx_ring[rx_tail];
    rx_tail = (uint16_t)((rx_tail + 1u) % RX_RING_SIZE);
    return c;
}

void usb_cdc_write(const char *data, uint16_t len)
{
    if (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED)
        return;
    for (uint16_t i = 0; i < len; i++) {
        uint16_t next = (uint16_t)((tx_head + 1u) % TX_RING_SIZE);
        if (next == tx_tail)
            return;                      /* ring full: drop the rest */
        tx_ring[tx_head] = (uint8_t)data[i];
        tx_head = next;
    }
}

void usb_cdc_pump(void)
{
    USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassData;

    if (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED || hcdc == NULL) {
        tx_tail = tx_head;               /* nobody listening: discard */
        return;
    }
    if (hcdc->TxState != 0 || tx_tail == tx_head)
        return;

    uint16_t n = 0;
    while (tx_tail != tx_head && n < sizeof(tx_packet)) {
        tx_packet[n++] = tx_ring[tx_tail];
        tx_tail = (uint16_t)((tx_tail + 1u) % TX_RING_SIZE);
    }
    USBD_CDC_SetTxBuffer(&hUsbDeviceFS, tx_packet, n);
    USBD_CDC_TransmitPacket(&hUsbDeviceFS);
}

int usb_cdc_dtr_event(void)
{
    if (dtr_event) {
        dtr_event = 0;
        return 1;
    }
    return 0;
}
