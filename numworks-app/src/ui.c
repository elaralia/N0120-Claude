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

/* ---- text, as the font draws it or scaled up ---- */
static int s_scale = UI_DEFAULT_SCALE;
static int s_gw, s_gh;          /* the font's cell, measured on first use */

/* Paint a space with the same fore- and background colour: what changes is
 * exactly one character cell. */
static void measure_font(void) {
  static eadk_color_t px[32 * 32];
  eadk_rect_t r = { 0, 0, 32, 32 };
  eadk_display_push_rect_uniform(r, 0x0000);
  eadk_point_t p = { 0, 0 };
  eadk_display_draw_string(" ", p, false, 0xFFFF, 0xFFFF);
  eadk_display_pull_rect(r, px);
  int w = 0, h = 0;
  while (w < 32 && px[w] == 0xFFFF) w++;
  while (h < 32 && px[h * 32] == 0xFFFF) h++;
  eadk_display_push_rect_uniform(r, UI_BG);
  s_gw = (w >= 5 && w < 32) ? w : 7;
  s_gh = (h >= 8 && h < 32) ? h : 14;
}

static int glyph_w(void) { if (!s_gw) measure_font(); return s_gw; }
static int glyph_h(void) { if (!s_gh) measure_font(); return s_gh; }

int ui_cell_h(void) { return s_scale == 1 ? glyph_h() : UI_BIG_LINE_H; }
int ui_cell_w(void) {
  return s_scale == 1 ? glyph_w() : (glyph_w() * UI_BIG_LINE_H + glyph_h() / 2) / glyph_h();
}
int ui_scale(void) { return s_scale; }
void ui_set_scale(int scale) { s_scale = scale == 2 ? 2 : 1; }

/* One line of text as the font draws it, and one scaled row. */
static eadk_color_t s_glyphs[EADK_SCREEN_WIDTH * 32];
static eadk_color_t s_wide[EADK_SCREEN_WIDTH];

/* Draw s with its top-left corner at pixel (x,y), cut at the right edge. */
static void draw_at(int x, int y, const char *s, eadk_color_t fg, eadk_color_t bg) {
  if (x < 0 || y < 0 || x >= EADK_SCREEN_WIDTH || y >= EADK_SCREEN_HEIGHT) return;
  int n = (int)strlen(s);
  int fit = (EADK_SCREEN_WIDTH - x) / UI_CH_W;
  if (n > fit) n = fit;
  if (n <= 0) return;
  char tmp[UI_MAX_COLS + 1];
  memcpy(tmp, s, (size_t)n);
  tmp[n] = '\0';
  eadk_point_t p = { (uint16_t)x, (uint16_t)y };
  if (s_scale == 1) {
    eadk_display_draw_string(tmp, p, false, fg, bg);
    return;
  }

  /* Big: draw it as the font does, read it back and push it scaled to the
   * big cell size. Drawn at (x,y), the unscaled text is inside the area the
   * scaled text covers, so none of it is left on screen. Where the unscaled
   * line would not fit on screen, draw it from the left edge instead. */
  int gw = glyph_w(), gh = glyph_h();
  int sw = n * gw;
  int dx = x + sw <= EADK_SCREEN_WIDTH ? x : 0;
  int dy = y + gh <= EADK_SCREEN_HEIGHT ? y : EADK_SCREEN_HEIGHT - gh;
  eadk_point_t q = { (uint16_t)dx, (uint16_t)dy };
  eadk_display_draw_string(tmp, q, false, fg, bg);
  eadk_rect_t src = { (uint16_t)dx, (uint16_t)dy, (uint16_t)sw, (uint16_t)gh };
  eadk_display_pull_rect(src, s_glyphs);
  int ow = n * UI_CH_W, oh = UI_CH_H;
  if (x + ow > EADK_SCREEN_WIDTH) ow = EADK_SCREEN_WIDTH - x;
  for (int oy = 0; oy < oh && y + oy < EADK_SCREEN_HEIGHT; oy++) {
    const eadk_color_t *line = s_glyphs + (oy * gh / oh) * sw;
    for (int ox = 0; ox < ow; ox++) s_wide[ox] = line[ox * sw / (n * UI_CH_W)];
    eadk_rect_t one = { (uint16_t)x, (uint16_t)(y + oy), (uint16_t)ow, 1 };
    eadk_display_push_rect(one, s_wide);
  }
}

void ui_text(int col, int row, const char *s, eadk_color_t fg, eadk_color_t bg) {
  draw_at(col * UI_CH_W, row * UI_CH_H, s, fg, bg);
}

/* Title bar. At 1x it is 18 px and row 1 starts under it at 14 px, as
 * before; at 2x it is exactly row 0. */
void ui_title(const char *s) {
  int h = s_scale == 1 ? UI_CH_H + 4 : UI_CH_H;
  eadk_rect_t bar = { 0, 0, EADK_SCREEN_WIDTH, (uint16_t)h };
  eadk_display_push_rect_uniform(bar, UI_ACCENT);
  draw_at(4, s_scale == 1 ? 2 : 0, s, UI_BG, UI_ACCENT);
}

void ui_status(const char *s, eadk_color_t fg) {
  eadk_rect_t bar = { 0, (uint16_t)(EADK_SCREEN_HEIGHT - UI_CH_H),
                      EADK_SCREEN_WIDTH, (uint16_t)UI_CH_H };
  eadk_display_push_rect_uniform(bar, UI_BG);
  draw_at(0, EADK_SCREEN_HEIGHT - UI_CH_H, s, fg, UI_BG);
}

/* Next line of s[0..n) at most `cols` wide, broken after a space where it
 * can be. Returns its length; *adv is how far to move to the next line. */
static size_t wrap_line(const char *s, size_t n, int cols, size_t *adv) {
  size_t i = 0;
  while (i < n && s[i] != '\n' && i < (size_t)cols) i++;
  if (i == n) { *adv = n; return n; }
  if (s[i] == '\n' || s[i] == ' ') { *adv = i + 1; return i; }
  size_t b = i;
  while (b > 0 && s[b - 1] != ' ') b--;
  if (b == 0) { *adv = i; return i; }     /* one long word: cut it */
  *adv = b;
  return b - 1;
}

int ui_para(int row, const char *s, eadk_color_t fg) {
  int cols = UI_COLS - 1;
  size_t n = strlen(s), pos = 0;
  char line[UI_MAX_COLS + 1];
  do {
    size_t adv, len = wrap_line(s + pos, n - pos, cols, &adv);
    if (row < UI_ROWS - 1) {
      memcpy(line, s + pos, len);
      line[len] = '\0';
      ui_text(1, row, line, fg, UI_BG);
    }
    row++;
    pos += adv;
  } while (pos < n);
  return row;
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
    int row = ui_para(s_scale == 1 ? 2 : 1,
                      s_scale == 1 ? "Type with the keypad. EXE=OK  Back=cancel  "
                                     "Del=backspace  (alpha/shift as usual)"
                                   : "EXE: OK  Back: quit",
                      UI_DIM) + 1;

    /* The buffer, wrapped at the screen width; if it is taller than the
     * space left, its last lines (where the cursor is). */
    char shown[512];
    size_t sl = len < sizeof(shown) - 1 ? len : sizeof(shown) - 1;
    for (size_t i = 0; i < sl; i++) shown[i] = masked ? '*' : buf[i];
    shown[sl] = '\0';

    int cols = UI_COLS;
    int avail = UI_ROWS - row;
    if (avail < 1) avail = 1;
    int lines = (int)(sl / (size_t)cols) + 1;      /* +1: the cursor's line */
    int first = lines > avail ? lines - avail : 0;
    char line[UI_MAX_COLS + 1];
    for (int l = first; l < lines; l++) {
      size_t from = (size_t)l * (size_t)cols;
      if (from > sl) break;
      size_t n = sl - from < (size_t)cols ? sl - from : (size_t)cols;
      memcpy(line, shown + from, n);
      line[n] = '\0';
      ui_text(0, row + (l - first), line, UI_FG, UI_BG);
    }
    ui_text((int)(sl % (size_t)cols), row + (int)(sl / (size_t)cols) - first, "_",
            UI_ACCENT, UI_BG);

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
  int sel = 0, top = 0;
  for (;;) {
    int first_row = s_scale == 1 ? 2 : 1;
    int visible = UI_ROWS - 1 - first_row;           /* last row: footer */
    if (visible < 1) visible = 1;
    if (sel < top) top = sel;
    if (sel >= top + visible) top = sel - visible + 1;

    ui_clear();
    ui_title(title);
    for (int i = top; i < count && i < top + visible; i++) {
      int row = first_row + (i - top);
      eadk_color_t fg = (i == sel) ? UI_BG : UI_FG;
      eadk_color_t bg = (i == sel) ? UI_ACCENT : UI_BG;
      if (i == sel) {
        eadk_rect_t r = { 0, (uint16_t)(row * UI_CH_H),
                          EADK_SCREEN_WIDTH, (uint16_t)UI_CH_H };
        eadk_display_push_rect_uniform(r, UI_ACCENT);
      }
      char line[UI_MAX_COLS + 1];
      snprintf_like(line, sizeof(line), items[i]);
      ui_text(1, row, line, fg, bg);
    }
    const char *foot = s_scale == 1 ? "Up/Down + EXE to select, Back to exit"
                                    : "EXE: pick  Back: exit";
    ui_text(0, UI_ROWS - 1, foot, UI_DIM, UI_BG);
    if (count > visible && (int)strlen(foot) + 6 <= UI_COLS) {
      char pos[8];
      int n = 0, a = sel + 1;
      if (a >= 10) pos[n++] = (char)('0' + a / 10);
      pos[n++] = (char)('0' + a % 10);
      pos[n++] = '/';
      if (count >= 10) pos[n++] = (char)('0' + count / 10);
      pos[n++] = (char)('0' + count % 10);
      pos[n] = '\0';
      ui_text(UI_COLS - n, UI_ROWS - 1, pos, UI_ACCENT, UI_BG);
    }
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
  c->footer = NULL;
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

/* Word-wrapped lines of the console text, at the current width. */
static int console_total_lines(UiConsole *c) {
  int lines = 0;
  size_t pos = 0, adv;
  do {
    wrap_line(c->buf + pos, c->len - pos, UI_COLS, &adv);
    pos += adv;
    lines++;
  } while (pos < c->len);
  if (c->len && c->buf[c->len - 1] == '\n') lines++;
  return lines;
}

void ui_console_render(UiConsole *c, const char *title) {
  ui_clear();
  ui_title(title);
  const int body_rows = UI_ROWS - 2;   /* leave title + status */
  int total = console_total_lines(c);
  if (c->follow || c->top_line > total - 1) {
    c->top_line = total > body_rows ? total - body_rows : 0;
  }

  char rowbuf[UI_MAX_COLS + 1];
  size_t pos = 0, adv;
  int line = 0;
  do {
    size_t n = wrap_line(c->buf + pos, c->len - pos, UI_COLS, &adv);
    if (line >= c->top_line && line < c->top_line + body_rows) {
      memcpy(rowbuf, c->buf + pos, n);
      rowbuf[n] = '\0';
      ui_text(0, 1 + line - c->top_line, rowbuf, UI_FG, UI_BG);
    }
    pos += adv;
    line++;
  } while (pos < c->len && line < c->top_line + body_rows);

  if (c->footer) {
    ui_text(0, UI_ROWS - 1, c->footer, UI_DIM, UI_BG);
    return;
  }
  ui_text(0, UI_ROWS - 1, s_scale == 1 ? "Up/Down scroll  Back=menu" : "Back: menu",
          UI_DIM, UI_BG);
  const char *mode = c->follow ? "LIVE" : "SCROLL";
  ui_text(UI_COLS - (int)strlen(mode), UI_ROWS - 1, mode, UI_ACCENT, UI_BG);
}

bool ui_console_handle(UiConsole *c, eadk_event_t e) {
  if (e == eadk_event_back) return false;
  if (e == eadk_event_up)   { c->follow = false; if (c->top_line > 0) c->top_line--; }
  if (e == eadk_event_down) { c->top_line++; }
  if (e == eadk_event_exe || e == eadk_event_ok) { c->follow = true; }
  return true;
}
