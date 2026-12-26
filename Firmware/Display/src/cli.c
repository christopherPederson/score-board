/*
 * USB command line for setting the display state from a terminal (PuTTY etc.).
 *
 * The CAN path stays dumb (raw driver/mask only). Letters and digits are turned
 * into segment masks here, using the segment maps from the HW description doc,
 * so typing "name home ABC" or "score away 12" works. `set`/`on`/`off` write
 * raw channel masks, exactly like a DISPLAY_STATE CAN frame would.
 */

#include "cli.h"
#include "display.h"
#include "font.h"
#include "usbd_cdc_if.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX 64u
#define MAX_TOKENS 4u

/* ===================================================================== */
/* Output helpers                                                         */
/* ===================================================================== */
static const char *const DRIVER_NAME[DISPLAY_DRIVER_COUNT] = {
    "home_name_1", "home_name_2", "home_name_3", "home_score",
    "away_name_1", "away_name_2", "away_name_3", "away_score",
    "period",
};

static void out(const char *s)
{
    usb_cdc_write(s, (uint16_t)strlen(s));
}

static void outf(const char *fmt, ...)
{
    char buf[96];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
        usb_cdc_write(buf, (uint16_t)((n < (int)sizeof(buf)) ? n : (int)sizeof(buf) - 1));
}

/* ===================================================================== */
/* Argument parsing                                                       */
/* ===================================================================== */
static int parse_uint(const char *s, uint32_t max, uint32_t *value)
{
    char *end;
    int base = (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10;
    unsigned long v = strtoul(s, &end, base);

    if (end == s || *end != '\0' || v > max)
        return -1;
    *value = (uint32_t)v;
    return 0;
}

static int side_base(const char *s, uint8_t home_idx, uint8_t away_idx)
{
    if (strcmp(s, "home") == 0)
        return home_idx;
    if (strcmp(s, "away") == 0)
        return away_idx;
    return -1;
}

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

/* ===================================================================== */
/* Commands                                                               */
/* ===================================================================== */
static void cmd_help(void)
{
    out("Commands (numbers are decimal or 0x hex):\r\n"
        "  help\r\n"
        "  status                     show the mask of every driver\r\n"
        "  can                        CAN bus diagnostics\r\n"
        "  clear                      blank the whole display\r\n"
        "  set <drv> <mask>           write a raw 16-bit channel mask to one driver\r\n"
        "  on <drv> <ch>              turn one channel (0-15) on, others unchanged\r\n"
        "  off <drv> <ch>             turn one channel (0-15) off, others unchanged\r\n"
        "  name <home|away> <text>    1-3 letters A-Z, '_' = blank digit\r\n"
        "  score <home|away> <0-99>   leading zero blanked\r\n"
        "Drivers: 0-2 home name, 3 home score, 4-6 away name, 7 away score, 8 period\r\n");
}

static void cmd_status(void)
{
    for (uint8_t i = 0; i < DISPLAY_DRIVER_COUNT; i++)
        outf("  %u  %-12s 0x%04X\r\n", (unsigned)i, DRIVER_NAME[i], (unsigned)display_get(i));
}

static void cmd_set(char **t, unsigned n)
{
    uint32_t drv, mask;

    if (n != 3 || parse_uint(t[1], DISPLAY_DRIVER_COUNT - 1u, &drv) || parse_uint(t[2], 0xFFFFu, &mask)) {
        out("usage: set <drv 0-8> <mask 0-0xFFFF>\r\n");
        return;
    }
    display_write((uint8_t)drv, (uint16_t)mask);
    outf("ok %u = 0x%04X\r\n", (unsigned)drv, (unsigned)mask);
}

static void cmd_channel(char **t, unsigned n, int on)
{
    uint32_t drv, ch;

    if (n != 3 || parse_uint(t[1], DISPLAY_DRIVER_COUNT - 1u, &drv) || parse_uint(t[2], 15u, &ch)) {
        out(on ? "usage: on <drv 0-8> <ch 0-15>\r\n" : "usage: off <drv 0-8> <ch 0-15>\r\n");
        return;
    }
    uint16_t mask = display_get((uint8_t)drv);
    mask = on ? (uint16_t)(mask | (1u << ch)) : (uint16_t)(mask & ~(1u << ch));
    display_write((uint8_t)drv, mask);
    outf("ok %u = 0x%04X\r\n", (unsigned)drv, (unsigned)mask);
}

static void cmd_name(char **t, unsigned n)
{
    int base = (n == 3) ? side_base(t[1], 0, 4) : -1;
    size_t len = (n == 3) ? strlen(t[2]) : 0;

    if (base < 0 || len < 1 || len > 3) {
        out("usage: name <home|away> <1-3 letters, '_' = blank>\r\n");
        return;
    }
    uint16_t glyph[3] = { 0, 0, 0 };
    for (size_t i = 0; i < len; i++) {
        char c = t[2][i];
        glyph[i] = font_name_glyph(c);
        if (glyph[i] == 0 && c != '_') {
            out("name: letters A-Z or '_' only\r\n");
            return;
        }
    }
    for (uint8_t i = 0; i < 3u; i++)
        display_write((uint8_t)(base + i), glyph[i]);
    out("ok\r\n");
}

static void cmd_score(char **t, unsigned n)
{
    int drv = (n == 3) ? side_base(t[1], 3, 7) : -1;
    uint32_t value;

    if (drv < 0 || parse_uint(t[2], 99u, &value)) {
        out("usage: score <home|away> <0-99>\r\n");
        return;
    }
    display_write((uint8_t)drv, font_score_mask((uint8_t)value));
    out("ok\r\n");
}

static void run_line(char *line)
{
    char *tok[MAX_TOKENS];
    unsigned n = 0;
    char *p = line;

    while (*p != '\0') {
        while (*p == ' ' || *p == '\t')
            *p++ = '\0';
        if (*p == '\0')
            break;
        if (n == MAX_TOKENS) {
            out("too many arguments\r\n");
            return;
        }
        tok[n++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t')
            p++;
    }
    if (n == 0)
        return;

    for (char *c = tok[0]; *c != '\0'; c++)
        *c = lower(*c);
    if (n > 1)
        for (char *c = tok[1]; *c != '\0'; c++)
            *c = lower(*c);

    if (strcmp(tok[0], "help") == 0 || strcmp(tok[0], "?") == 0) {
        cmd_help();
    } else if (strcmp(tok[0], "status") == 0) {
        cmd_status();
    } else if (strcmp(tok[0], "can") == 0) {
        char buf[512];
        can_debug_text(buf, sizeof(buf));
        out(buf);
    } else if (strcmp(tok[0], "clear") == 0) {
        display_blank_all();
        out("ok\r\n");
    } else if (strcmp(tok[0], "set") == 0) {
        cmd_set(tok, n);
    } else if (strcmp(tok[0], "on") == 0) {
        cmd_channel(tok, n, 1);
    } else if (strcmp(tok[0], "off") == 0) {
        cmd_channel(tok, n, 0);
    } else if (strcmp(tok[0], "name") == 0) {
        cmd_name(tok, n);
    } else if (strcmp(tok[0], "score") == 0) {
        cmd_score(tok, n);
    } else {
        out("unknown command, try 'help'\r\n");
    }
}

/* ===================================================================== */
/* Line editor                                                            */
/* ===================================================================== */
static char line_buf[LINE_MAX];
static uint8_t line_len;
static uint8_t last_was_cr;

static void prompt(void)
{
    out("> ");
}

int cli_init(void)
{
    return usb_cdc_init();
}

void cli_poll(void)
{
    if (usb_cdc_dtr_event()) {
        line_len = 0;
        out("\r\nScoreboard display - USB command line. Type 'help'.\r\n");
        prompt();
    }

    int c;
    while ((c = usb_cdc_getc()) >= 0) {
        if (c == '\r' || c == '\n') {
            if (c == '\n' && last_was_cr) {      /* second half of CRLF */
                last_was_cr = 0;
                continue;
            }
            last_was_cr = (c == '\r');
            out("\r\n");
            line_buf[line_len] = '\0';
            line_len = 0;
            run_line(line_buf);
            prompt();
        } else if (c == 0x08 || c == 0x7F) {
            last_was_cr = 0;
            if (line_len > 0) {
                line_len--;
                out("\b \b");
            }
        } else if (c >= 0x20 && c < 0x7F) {
            last_was_cr = 0;
            if (line_len < LINE_MAX - 1u) {
                char ch = (char)c;
                line_buf[line_len++] = ch;
                usb_cdc_write(&ch, 1);
            }
        }
    }

    usb_cdc_pump();
}
