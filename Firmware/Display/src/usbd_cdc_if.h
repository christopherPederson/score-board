#ifndef USBD_CDC_IF_H
#define USBD_CDC_IF_H

#include <stdint.h>

/* Bring up the USB device as a CDC virtual COM port. Returns 0 on success. */
int usb_cdc_init(void);

/* Next received byte, or -1 if none. */
int usb_cdc_getc(void);

/* Queue bytes for the host. Silently dropped if the port is not open/configured. */
void usb_cdc_write(const char *data, uint16_t len);

/* Push queued bytes to the host; call regularly from the main loop. */
void usb_cdc_pump(void);

/* Returns 1 once each time the host terminal asserts DTR (port opened), else 0. */
int usb_cdc_dtr_event(void);

#endif /* USBD_CDC_IF_H */
