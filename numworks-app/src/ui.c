#include "ui.h"
#include <string.h>

/* Copy a C string into dst with truncation (defined later). */
static void snprintf_like(char *dst, size_t cap, const char *src);

const eadk_color_t UI_BG     = 0x0000;  /* black           */
const eadk_color_t UI_FG     = 0xFFFF;  /* white           */
const eadk_color_t UI_ACCENT = 0xFD20;  /* orange-ish      */
const eadk_color_t UI_DIM    = 0x8410;  /* grey            */

void ui_fill(eadk_color_t c) {
  eadk_display_push_rect_uniform(eadk_screen_rect, c);
}

void ui_clear(void) { ui_fill(UI_BG); }

void ui_text(int col, int row, const char *s, eadk_color_t fg, eadk_color_t bg) {
  eadk_point_t p = { (uint16_t)(col * UI_CH_W), (uint16_t)(row * UI_CH_H) };
  eadk_display_draw_string(s, p, false, fg, bg);
}

void ui_title(const char *s) {
  eadk_rect_t bar = { 0, 0, EADK_SCREEN_WIDTH, UI_CH_H + 4 };
  eadk_display_push_rect_uniform(bar, UI_ACCENT);
  eadk_point_t p = { 4, 2 };
  eadk_display_draw_string(s, p, false, UI_BG, UI_ACCENT);
}

void ui_status(const char *s, eadk_color_t fg) {
  eadk_rect_t bar = { 0, EADK_SCREEN_HEIGHT - UI_CH_H,
                      EADK_SCREEN_WIDTH, UI_CH_H };
  eadk_display_push_rect_uniform(bar, UI_BG);
  ui_text(0, UI_ROWS - 1, s, fg, UI_BG);
}

/* ---- keypad -> ASCII ---- */
int ui_event_to_ascii(eadk_event_t e) {
  switch (e) {
    case eadk_event_zero:  return '0';
    case eadk_event_one:   return '1';
    case eadk_event_two:   return '2';
    case eadk_event_three: return '3';
    case eadk_event_four:  return '4';
    case eadk_event_five:  return '5';
    case eadk_event_six:   return '6';
    case eadk_event_seven: return '7';
    case eadk_event_eight: return '8';
    case eadk_event_nine:  return '9';
    case eadk_event_dot:   return '.';
    case eadk_event_comma: return ',';
    case eadk_event_plus:  return '+';
    case eadk_event_minus: return '-';
    case eadk_event_multiplication: return '*';
    case eadk_event_division:       return '/';
    case eadk_event_left_parenthesis:  return '(';
    case eadk_event_right_parenthesis: return ')';
    case eadk_event_space:   return ' ';
    case eadk_event_question: return '?';
    case eadk_event_exclamation: return '!';
    case eadk_event_equal:   return '=';
    case eadk_event_lower:   return '<';
    case eadk_event_greater: return '>';
    case eadk_event_colon:   return ':';
    case eadk_event_semicolon: return ';';
    case eadk_event_double_quotes: return '"';
    case eadk_event_percent: return '%';
    case eadk_event_underscore: return '_';
    case eadk_event_left_bracket:  return '[';
    case eadk_event_right_bracket: return ']';
    case eadk_event_left_brace:  return '{';
    case eadk_event_right_brace: return '}';
    default: break;
  }
  /* Letters: the enum has gaps, so map each explicitly. */
  switch (e) {
    case eadk_event_lower_a: return 'a'; case eadk_event_upper_a: return 'A';
    case eadk_event_lower_b: return 'b'; case eadk_event_upper_b: return 'B';
    case eadk_event_lower_c: return 'c'; case eadk_event_upper_c: return 'C';
    case eadk_event_lower_d: return 'd'; case eadk_event_upper_d: return 'D';
    case eadk_event_lower_e: return 'e'; case eadk_event_upper_e: return 'E';
    case eadk_event_lower_f: return 'f'; case eadk_event_upper_f: return 'F';
    case eadk_event_lower_g: return 'g'; case eadk_event_upper_g: return 'G';
    case eadk_event_lower_h: return 'h'; case eadk_event_upper_h: return 'H';
    case eadk_event_lower_i: return 'i'; case eadk_event_upper_i: return 'I';
    case eadk_event_lower_j: return 'j'; case eadk_event_upper_j: return 'J';
    case eadk_event_lower_k: return 'k'; case eadk_event_upper_k: return 'K';
    case eadk_event_lower_l: return 'l'; case eadk_event_upper_l: return 'L';
    case eadk_event_lower_m: return 'm'; case eadk_event_upper_m: return 'M';
    case eadk_event_lower_n: return 'n'; case eadk_event_upper_n: return 'N';
    case eadk_event_lower_o: return 'o'; case eadk_event_upper_o: return 'O';
    case eadk_event_lower_p: return 'p'; case eadk_event_upper_p: return 'P';
    case eadk_event_lower_q: return 'q'; case eadk_event_upper_q: return 'Q';
    case eadk_event_lower_r: return 'r'; case eadk_event_upper_r: return 'R';
    case eadk_event_lower_s: return 's'; case eadk_event_upper_s: return 'S';
    case eadk_event_lower_t: return 't'; case eadk_event_upper_t: return 'T';
    case eadk_event_lower_u: return 'u'; case eadk_event_upper_u: return 'U';
    case eadk_event_lower_v: return 'v'; case eadk_event_upper_v: return 'V';
    case eadk_event_lower_w: return 'w'; case eadk_event_upper_w: return 'W';
    case eadk_event_lower_x: return 'x'; case eadk_event_upper_x: return 'X';
    case eadk_event_lower_y: return 'y'; case eadk_event_upper_y: return 'Y';
    case eadk_event_lower_z: return 'z'; case eadk_event_upper_z: return 'Z';
    default: return -1;
  }
}

/* ---- single-line editor ---- */
bool ui_input_line(const char *title, char *buf, size_t cap, bool masked) {
  size_t len = strlen(buf);
  for (;;) {
    ui_clear();
    ui_title(title);
    ui_text(0, 2, "Type with the keypad. EXE=OK  Back=cancel", UI_DIM, UI_BG);
    ui_text(0, 3, "Del=backspace  (alpha/shift as usual)", UI_DIM, UI_BG);

    /* Render current buffer, wrapped across rows starting at row 5. */
    char shown[256];
    size_t sl = len < sizeof(shown) - 1 ? len : sizeof(shown) - 1;
    for (size_t i = 0; i < sl; i++) shown[i] = masked ? '*' : buf[i];
    shown[sl] = '\0';

    int row = 5, col = 0;
    char line[UI_COLS + 1];
    size_t idx = 0;
    for (size_t i = 0; i <= sl; i++) {
      if (i == sl || col >= UI_COLS) {
        line[idx] = '\0';
        ui_text(0, row, line, UI_FG, UI_BG);
        row++; col = 0; idx = 0;
        if (i == sl) break;
      }
      line[idx++] = shown[i];
      col++;
    }
    /* cursor */
    ui_text((int)(sl % UI_COLS), 5 + (int)(sl / UI_COLS), "_", UI_ACCENT, UI_BG);

    int32_t timeout = 20000;
    eadk_event_t e = eadk_event_get(&timeout);
    if (e == eadk_event_back) return false;
    if (e == eadk_event_exe || e == eadk_event_ok) { buf[len] = '\0'; return true; }
    if (e == eadk_event_backspace) { if (len) len--; buf[len] = '\0'; continue; }
    int c = ui_event_to_ascii(e);
    if (c >= 0 && len < cap - 1) { buf[len++] = (char)c; buf[len] = '\0'; }
  }
}

/* ---- vertical menu ---- */
int ui_menu(const char *title, const char *const *items, int count) {
  int sel = 0;
  for (;;) {
    ui_clear();
    ui_title(title);
    for (int i = 0; i < count; i++) {
      eadk_color_t fg = (i == sel) ? UI_BG : UI_FG;
      eadk_color_t bg = (i == sel) ? UI_ACCENT : UI_BG;
      if (i == sel) {
        eadk_rect_t r = { 0, (uint16_t)((2 + i) * UI_CH_H),
                          EADK_SCREEN_WIDTH, UI_CH_H };
        eadk_display_push_rect_uniform(r, UI_ACCENT);
      }
      char line[UI_COLS + 1];
      snprintf_like(line, sizeof(line), items[i]);
      ui_text(1, 2 + i, line, fg, bg);
    }
    ui_text(0, UI_ROWS - 1, "Up/Down + EXE to select, Back to exit",
            UI_DIM, UI_BG);
    int32_t timeout = 30000;
    eadk_event_t e = eadk_event_get(&timeout);
    if (e == eadk_event_back) return -1;
    if (e == eadk_event_up) sel = (sel + count - 1) % count;
    else if (e == eadk_event_down) sel = (sel + 1) % count;
    else if (e == eadk_event_exe || e == eadk_event_ok) return sel;
  }
}

/* tiny helper to copy a C string with truncation (avoids pulling snprintf for
 * the simple menu case) */
static void snprintf_like(char *dst, size_t cap, const char *src) {
  size_t i = 0;
  for (; src[i] && i < cap - 1; i++) dst[i] = src[i];
  dst[i] = '\0';
}

/* ---- scrolling console ---- */
void ui_console_init(UiConsole *c, char *storage, size_t cap) {
  c->buf = storage; c->cap = cap; c->len = 0;
  c->top_line = 0; c->follow = true;
  if (cap) storage[0] = '\0';
}

void ui_console_append(UiConsole *c, const char *text, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (c->len + 1 >= c->cap) {
      /* drop oldest 25% to make room (ring-ish, keeps recent context) */
      size_t drop = c->cap / 4;
      if (drop >= c->len) { c->len = 0; }
      else { memmove(c->buf, c->buf + drop, c->len - drop); c->len -= drop; }
    }
    c->buf[c->len++] = text[i];
  }
  c->buf[c->len] = '\0';
}

/* Compute wrapped lines and render the visible window. */
static int console_total_lines(UiConsole *c) {
  int lines = 1, col = 0;
  for (size_t i = 0; i < c->len; i++) {
    if (c->buf[i] == '\n') { lines++; col = 0; }
    else if (++col >= UI_COLS) { lines++; col = 0; }
  }
  return lines;
}

void ui_console_render(UiConsole *c, const char *title) {
  ui_clear();
  ui_title(title);
  const int body_rows = UI_ROWS - 2;   /* leave title + status */
  int total = console_total_lines(c);
  if (c->follow) {
    c->top_line = total > body_rows ? total - body_rows : 0;
  }

  int line = 0, col = 0, row = 0;
  char rowbuf[UI_COLS + 1]; int ridx = 0;
  for (size_t i = 0; i <= c->len; i++) {
    char ch = (i < c->len) ? c->buf[i] : '\n';
    bool wrap = (ch == '\n') || (col >= UI_COLS);
    if (ch != '\n' && col < UI_COLS) { /* normal char */
      if (line >= c->top_line && line < c->top_line + body_rows && ridx < UI_COLS)
        rowbuf[ridx++] = ch;
      col++;
      continue;
    }
    if (wrap) {
      if (line >= c->top_line && line < c->top_line + body_rows) {
        rowbuf[ridx] = '\0';
        ui_text(0, 1 + row, rowbuf, UI_FG, UI_BG);
        row++;
      }
      ridx = 0; col = 0; line++;
      if (ch != '\n') { /* the char that caused wrap still needs placing */
        if (line >= c->top_line && line < c->top_line + body_rows && ridx < UI_COLS)
          rowbuf[ridx++] = ch;
        col++;
      }
    }
  }
  char foot[UI_COLS + 1];
  const char *mode = c->follow ? "LIVE" : "SCROLL";
  snprintf_like(foot, sizeof(foot), mode);
  ui_text(0, UI_ROWS - 1, "Up/Down scroll  Back=menu", UI_DIM, UI_BG);
  ui_text(UI_COLS - 7, UI_ROWS - 1, foot, UI_ACCENT, UI_BG);
}

bool ui_console_handle(UiConsole *c, eadk_event_t e) {
  if (e == eadk_event_back) return false;
  if (e == eadk_event_up)   { c->follow = false; if (c->top_line > 0) c->top_line--; }
  if (e == eadk_event_down) { c->top_line++; }
  if (e == eadk_event_exe || e == eadk_event_ok) { c->follow = true; }
  return true;
}
