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

/* Small font cell metrics on Epsilon. */
#define UI_CH_W   7
#define UI_CH_H   14
#define UI_COLS   (EADK_SCREEN_WIDTH / UI_CH_W)     /* ~45 */
#define UI_ROWS   (EADK_SCREEN_HEIGHT / UI_CH_H)    /* ~17 */

extern const eadk_color_t UI_BG;
extern const eadk_color_t UI_FG;
extern const eadk_color_t UI_ACCENT;
extern const eadk_color_t UI_DIM;

void ui_clear(void);
void ui_fill(eadk_color_t c);
void ui_title(const char *s);
/* Draw a string at character cell (col,row), small font. */
void ui_text(int col, int row, const char *s, eadk_color_t fg, eadk_color_t bg);
/* Centered status line near the bottom. */
void ui_status(const char *s, eadk_color_t fg);

/* Map a resolved keypad event to an ASCII char, or -1 if not printable. */
int ui_event_to_ascii(eadk_event_t e);

/* Modal single-line text editor. Pre-fills `buf`. Returns true if the user
 * pressed EXE/OK (submitted), false on Back (cancelled). If `masked`, shows '*'
 * per character (for the API key / password). */
bool ui_input_line(const char *title, char *buf, size_t cap, bool masked);

/* Modal vertical menu. Returns selected index, or -1 if Back pressed. */
int ui_menu(const char *title, const char *const *items, int count);

/* ---- Scrolling read-only console (for the streamed reply) ---- */
typedef struct {
  char   *buf;        /* caller-owned text storage */
  size_t  cap;
  size_t  len;
  int     top_line;   /* first visible wrapped line */
  bool    follow;     /* auto-scroll to bottom as text arrives */
} UiConsole;

void ui_console_init(UiConsole *c, char *storage, size_t cap);
void ui_console_append(UiConsole *c, const char *text, size_t n);
void ui_console_render(UiConsole *c, const char *title);
/* Handle an up/down/back event for scrolling. Returns false if Back. */
bool ui_console_handle(UiConsole *c, eadk_event_t e);

#endif /* NWAPP_UI_H */
