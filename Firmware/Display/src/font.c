#include "font.h"

/* ===================================================================== */
/* 16-segment name digit: segment bit = TLC59116 OUT number              */
/* ===================================================================== */
#define Sf (1u<<0)
#define Sg (1u<<1)
#define St (1u<<2)
#define Ss (1u<<3)
#define Su (1u<<4)
#define Sh (1u<<5)
#define Sk (1u<<6)
#define Sm (1u<<7)
#define Sa (1u<<8)
#define Sb (1u<<9)
#define Sn (1u<<10)
#define Sc (1u<<11)
#define Sp (1u<<12)
#define Sr (1u<<13)
#define Sd (1u<<14)
#define Se (1u<<15)

#define N_TOP  (Sa | Sb)
#define N_BOT  (Sf | Se)
#define N_UL   Sh
#define N_LL   Sg
#define N_UR   Sc
#define N_LR   Sd
#define N_ML   Su
#define N_MR   Sp
#define N_MID  (Su | Sp)
#define N_NW   Sk
#define N_NE   Sn
#define N_SW   St
#define N_SE   Sr
#define N_CL   Ss
#define N_CEN  (Sm | Ss)

static const uint16_t FONT_AZ[26] = {
/* A */ N_TOP|N_UL|N_UR|N_LL|N_LR|N_MID,
/* B */ N_TOP|N_UR|N_LR|N_BOT|N_MR|N_CEN,
/* C */ N_TOP|N_UL|N_LL|N_BOT,
/* D */ N_TOP|N_UR|N_LR|N_BOT|N_CEN,
/* E */ N_TOP|N_UL|N_LL|N_BOT|N_ML,
/* F */ N_TOP|N_UL|N_LL|N_ML,
/* G */ N_TOP|N_UL|N_LL|N_BOT|N_LR|N_MR,
/* H */ N_UL|N_LL|N_UR|N_LR|N_MID,
/* I */ N_TOP|N_BOT|N_CEN,
/* J */ N_UR|N_LR|N_BOT|N_LL,
/* K */ N_UL|N_LL|N_ML|N_NE|N_SE,
/* L */ N_UL|N_LL|N_BOT,
/* M */ N_UL|N_LL|N_UR|N_LR|N_NW|N_NE,
/* N */ N_UL|N_LL|N_UR|N_LR|N_NW|N_SE,
/* O */ N_TOP|N_UL|N_LL|N_UR|N_LR|N_BOT,
/* P */ N_TOP|N_UL|N_LL|N_UR|N_MID,
/* Q */ N_TOP|N_UL|N_LL|N_UR|N_LR|N_BOT|N_SE,
/* R */ N_TOP|N_UL|N_LL|N_UR|N_MID|N_SE,
/* S */ N_TOP|N_UL|N_MID|N_LR|N_BOT,
/* T */ N_TOP|N_CEN,
/* U */ N_UL|N_LL|N_UR|N_LR|N_BOT,
/* V */ N_UL|N_LL|N_SW|N_NE,     /* "|/": the lower diagonals meet at the centre, not the bottom */
/* W */ N_UL|N_LL|N_UR|N_LR|N_SW|N_SE,
/* X */ N_NW|N_NE|N_SW|N_SE,
/* Y */ N_NW|N_NE|N_CL,
/* Z */ N_TOP|N_NE|N_SW|N_BOT,
};

static const uint16_t FONT_DIGITS[10] = {
/* 0 */ N_TOP|N_UL|N_LL|N_UR|N_LR|N_BOT|N_NE|N_SW,
/* 1 */ N_UR|N_LR|N_NE,
/* 2 */ N_TOP|N_UR|N_MID|N_LL|N_BOT,
/* 3 */ N_TOP|N_UR|N_MR|N_LR|N_BOT,
/* 4 */ N_UL|N_UR|N_MID|N_LR,
/* 5 */ N_TOP|N_UL|N_MID|N_LR|N_BOT,
/* 6 */ N_TOP|N_UL|N_LL|N_BOT|N_LR|N_MID,
/* 7 */ N_TOP|N_UR|N_LR,
/* 8 */ N_TOP|N_UL|N_UR|N_LL|N_LR|N_BOT|N_MID,
/* 9 */ N_TOP|N_UL|N_UR|N_MID|N_LR|N_BOT,
};

/* ===================================================================== */
/* 7-segment digits, segment order A..G -> TLC59116 output number        */
/* score digit 1 (left) / digit 2 (right) share one driver; period has   */
/* its own.                                                               */
/* ===================================================================== */
static const uint8_t LEFT_SEG_OUT[7]   = { 14, 15,  8,  9, 10, 13, 12 };
static const uint8_t RIGHT_SEG_OUT[7]  = {  2,  3,  5,  6,  7,  1,  0 };
static const uint8_t PERIOD_SEG_OUT[7] = { 14, 15,  0,  1,  2, 13, 12 };

/* per numeral, bit0=A .. bit6=G */
static const uint8_t FONT_09[10] = {
    0x3Fu, 0x06u, 0x5Bu, 0x4Fu, 0x66u,   /* 0 1 2 3 4 */
    0x6Du, 0x7Du, 0x07u, 0x7Fu, 0x6Fu,   /* 5 6 7 8 9 */
};

#define BLANK_DIGIT 0xFFu

static uint16_t digit_mask(const uint8_t *seg_out, uint8_t digit)
{
    uint16_t mask = 0;

    if (digit < 10u) {
        for (uint8_t s = 0; s < 7u; s++)
            if (FONT_09[digit] & (1u << s))
                mask |= (uint16_t)(1u << seg_out[s]);
    }
    return mask;
}

uint16_t font_name_glyph(char c)
{
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z')
        return FONT_AZ[c - 'A'];
    if (c >= '0' && c <= '9')
        return FONT_DIGITS[c - '0'];
    if (c == '-')
        return N_MID;
    return 0;
}

uint16_t font_score_mask(uint8_t value)
{
    if (value > 99u)
        value = 99u;
    uint8_t tens = (uint8_t)(value / 10u);
    uint8_t ones = (uint8_t)(value % 10u);

    return (uint16_t)(digit_mask(LEFT_SEG_OUT, tens ? tens : BLANK_DIGIT) |
                      digit_mask(RIGHT_SEG_OUT, ones));
}

uint16_t font_period_mask(uint8_t digit)
{
    return digit_mask(PERIOD_SEG_OUT, digit);
}

/* Extra period glyphs, bit0=A .. bit6=G */
#define GLYPH_F  0x71u   /* final       */
#define GLYPH_o  0x5Cu   /* overtime    */
#define GLYPH_S  0x6Du   /* shootout    */
#define GLYPH_MINUS 0x40u

uint16_t font_period_char(char c)
{
    uint8_t segs;
    uint16_t mask = 0;

    if (c >= '0' && c <= '9')
        return font_period_mask((uint8_t)(c - '0'));
    switch (c) {
    case 'F': case 'f': segs = GLYPH_F; break;
    case 'O': case 'o': segs = GLYPH_o; break;
    case 'S': case 's': segs = GLYPH_S; break;
    case '-':           segs = GLYPH_MINUS; break;
    default:            return 0;
    }
    for (uint8_t s = 0; s < 7u; s++)
        if (segs & (1u << s))
            mask |= (uint16_t)(1u << PERIOD_SEG_OUT[s]);
    return mask;
}
