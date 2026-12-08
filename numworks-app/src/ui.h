/* ui.h — Minimal text UI helpers for the NumWorks screen (320x240).
 *
 * Uses only EADK display + event calls. Text entry is driven by the calculator
 * keypad: eadk_event_get() already resolves shift/alpha, so we map the printable
 * event codes to ASCII.
 */

#ifndef NWAPP_UI_H
#define NWAPP_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <eadk.h>

/* Text is Epsilon's small font, drawn as it is or scaled up. Its cell is
 * 7x14 on stock Epsilon and 10x18 on the N0120-Claude Epsilon build (which
 * draws all small text with the large font), so the app measures it on
 * first use. Big text scales it (nearest neighbour) to 28 px lines: 22x8
 * characters on stock Epsilon. UI_COLS/UI_ROWS follow the current size;
 * buffers use UI_MAX_COLS. */
#define UI_MAX_COLS   (EADK_SCREEN_WIDTH / 7)   /* 45: narrowest cell */
#define UI_CH_W       ui_cell_w()
#define UI_CH_H       ui_cell_h()
#define UI_COLS       (EADK_SCREEN_WIDTH / UI_CH_W)
#define UI_ROWS       (EADK_SCREEN_HEIGHT / UI_CH_H)
#define UI_BIG_LINE_H 28

#ifndef UI_DEFAULT_SCALE    /* make BIG_TEXT=0 builds with 1 */
#define UI_DEFAULT_SCALE 2
#endif

int  ui_cell_w(void);
int  ui_cell_h(void);
int  ui_scale(void);            /* 1: font as is, 2: big */
void ui_set_scale(int scale);

extern const eadk_color_t UI_BG;
extern const eadk_color_t UI_FG;
extern const eadk_color_t UI_ACCENT;
extern const eadk_color_t UI_DIM;

void ui_clear(void);
void ui_fill(eadk_color_t c);
void ui_title(const char *s);
/* Draw a string at character cell (col,row), cut off at the screen edge. */
void ui_text(int col, int row, const char *s, eadk_color_t fg, eadk_color_t bg);
/* Word-wrapped paragraph from column 1 of `row`; returns the row after it.
 * Rows past the status line are not drawn. */
int ui_para(int row, const char *s, eadk_color_t fg);
/* Centered status line near the bottom. */
void ui_status(const char *s, eadk_color_t fg);

/* Map a resolved keypad event to an ASCII char, or -1 if not printable. */
int ui_event_to_ascii(eadk_event_t e);

/* Modal single-line text editor. Pre-fills `buf`. Returns true if the user
 * pressed EXE/OK (submitted), false on Back (cancelled). If `masked`, shows '*'
 * per character (for the API key / password). */
bool ui_input_line(const char *title, char *buf, size_t cap, bool masked);

/* Modal vertical menu, scrolling if it does not fit. Returns the selected
 * index, or -1 if Back pressed. */
int ui_menu(const char *title, const char *const *items, int count);

/* ---- Scrolling read-only console (for the streamed reply) ---- */
typedef struct {
  char   *buf;        /* caller-owned text storage */
  size_t  cap;
  size_t  len;
  int     top_line;   /* first visible wrapped line */
  bool    follow;     /* auto-scroll to bottom as text arrives */
  const char *footer; /* bottom line in place of the default; NULL: default */
} UiConsole;

void ui_console_init(UiConsole *c, char *storage, size_t cap);
void ui_console_append(UiConsole *c, const char *text, size_t n);
void ui_console_render(UiConsole *c, const char *title);
/* Handle an up/down/back event for scrolling. Returns false if Back. */
bool ui_console_handle(UiConsole *c, eadk_event_t e);

#endif /* NWAPP_UI_H */
