#ifndef FONT_H
#define FONT_H

#include <stdint.h>

/* Segment masks (bit N = TLC59116 OUT<N>) for the display hardware, using the
 * segment maps in HW_Docs. */

/* One 16-segment name digit: 'A'-'Z', 'a'-'z', '0'-'9' or '-'. Anything else gives 0 (blank). */
uint16_t font_name_glyph(char c);

/* One 2-digit score module: 0-99 (larger values clamp to 99), leading zero blanked. */
uint16_t font_score_mask(uint8_t value);

/* The single period digit: 0-9. Anything else gives 0 (blank). */
uint16_t font_period_mask(uint8_t digit);

/* Period digit from a character: '0'-'9', 'F' (final), 'o' (overtime),
 * 'S' (shootout), '-'. Anything else gives 0 (blank). */
uint16_t font_period_char(char c);

#endif /* FONT_H */
