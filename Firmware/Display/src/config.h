#ifndef CONFIG_H
#define CONFIG_H

/* Bench options. Change a value and reflash. */

/* 1: run a self-test on this board by itself - every RANDOM_TEST_PERIOD_MS the
 *    whole display is redrawn with random characters (random letters on the six
 *    name digits, random 0-99 on both scores, a random digit on the period).
 *    No controller needed.
 * 0: display only shows what it is sent over CAN. */
#define RANDOM_TEST_ENABLED     0

/* Redraw interval for the random-character test (1000 ms = 1 Hz). */
#define RANDOM_TEST_PERIOD_MS   1000u

/* 1: start the USB virtual COM port + command line (see cli.c).
 * Needs the USB D+/D- rework (HW_Docs issue 4); a board without it just
 * does not enumerate. */
#define USB_CLI_ENABLED         1

#endif /* CONFIG_H */
