#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdint.h>

/* driver_index order matches ../../CAN_PROTOCOL.md */
#define DISPLAY_DRIVER_COUNT 9u

/* Write a 16-bit channel mask (bit N = TLC59116 OUT<N>) to one driver. */
void display_write(uint8_t driver, uint16_t mask);

/* Last mask written to a driver. */
uint16_t display_get(uint8_t driver);

/* All outputs off. */
void display_blank_all(void);

/* CAN diagnostics text (USB command line "can"). */
void can_debug_text(char *buf, unsigned len);

#endif /* DISPLAY_H */
