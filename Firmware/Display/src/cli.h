#ifndef CLI_H
#define CLI_H

/* Start the USB virtual COM port and the command line on it. Returns 0 on success. */
int cli_init(void);

/* Service the command line and the USB transmit queue; call from the main loop. */
void cli_poll(void);

#endif /* CLI_H */
