/* xkcd — read xkcd comics on the calculator, through the Claude bridge.
 *
 * The bridge (Stamp-S3Bat, see esp32/main/xkcd.c) downloads a comic from
 * xkcd.com, decodes it, and keeps it. This app then asks for views of it the
 * way the Photos app asks for views of a photo: the bridge crops and scales
 * the part on screen and sends it as a small JPEG, which TJpgDec draws.
 *
 *   Left / Right   previous / next comic (when not zoomed)
 *   + / -          zoom in / out; arrows move around when zoomed
 *   OK / EXE       title, date and the alt text (the hover text)
 *   Up             the latest comic (when not zoomed)
 *   Down           a random comic (when not zoomed)
 *   0-9            go to a comic by number
 *   Back           zoom out, then quit
 */
#include <eadk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "link.h"
#include "uart.h"
#include "ui.h"
#include "tjpgd.h"

const char eadk_app_name[] __attribute__((section(".rodata.eadk_app_name"))) = "xkcd";
const uint32_t eadk_api_level __attribute__((section(".rodata.eadk_api_level"))) = 0;

#define SCR_W EADK_SCREEN_WIDTH
#define SCR_H EADK_SCREEN_HEIGHT
#define BAR_H 26
#define VIEW_Y BAR_H
#define VIEW_W SCR_W
#define VIEW_H (SCR_H - BAR_H)

static const eadk_color_t C_WHITE = 0xFFFF;
static const eadk_color_t C_BAR   = 0x2104;   /* dark grey */
static const eadk_color_t C_SEL   = 0xFD20;   /* orange */
static const eadk_color_t C_PAPER = 0xFFFF;   /* behind the comic: xkcd is black on white */
static const eadk_color_t C_BARDIM = 0xBDF7;  /* light grey on the bar */

/* ---------------- messages ---------------- */

static void message(const char *l1, const char *l2, eadk_color_t c) {
  ui_set_scale(2);
  ui_clear();
  ui_title("xkcd");
  int row = ui_para(1, l1, c) + 1;
  if (l2) ui_para(row, l2, UI_DIM);
}

static void wait_key(int32_t ms) {
  int32_t t = ms;
  eadk_event_get(&t);
}

/* The bridge deep-sleeps after a couple of minutes without a frame from us,
 * and the frame that wakes it is lost. So after a quiet minute, ping it first
 * and keep pinging until it answers. */
static uint64_t g_last_ok;
static bool g_ever_ok;

static void bridge_ok(void) { g_last_ok = eadk_timing_millis(); g_ever_ok = true; }

static bool ensure_awake(void) {
  if (g_ever_ok && eadk_timing_millis() - g_last_ok < 60000) return true;
  if (link_handshake(300)) { bridge_ok(); return true; }
  for (int attempt = 0; attempt < 15; attempt++) {
    message("Waking the bridge...", "Back to cancel", UI_FG);
    int32_t t = 1;
    if (eadk_event_get(&t) == eadk_event_back) return false;
    if (link_handshake(800)) { bridge_ok(); return true; }
  }
  message("Bridge not answering.", "Is it on and charged?", UI_ACCENT);
  wait_key(3000);
  return false;
}

static char g_err[96];

static void take_err(const uint8_t *p, uint16_t len) {
  ClaudeLinkErr er;
  memset(&er, 0, sizeof(er));
  memcpy(&er, p, sizeof(er) < len ? sizeof(er) : len);
  er.msg[sizeof(er.msg) - 1] = 0;
  snprintf(g_err, sizeof(g_err), "%s", er.msg[0] ? er.msg : "bridge error");
}

/* ---------------- loading a comic ---------------- */

typedef struct {
  uint32_t num, latest;
  unsigned w, h;
  unsigned year, month, day;
  char title[64];
  char alt[CLAUDE_LINK_MAX_PAYLOAD];
} comic;

static comic g_comic;                 /* the comic the bridge holds */
static bool g_have;

typedef struct {
  bool info, done, error;
  comic c;
} get_ctx;

static bool get_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  get_ctx *g = cx;
  switch (ty) {
    case CLT_LOG: {                   /* progress from the bridge */
      char s[64];
      unsigned n = len < sizeof(s) - 1 ? len : sizeof(s) - 1;
      memcpy(s, p, n);
      s[n] = 0;
      while (n && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
      ui_status(s, UI_DIM);
      return true;
    }
    case CLT_XKCD_INFO: {
      if (len < sizeof(ClaudeLinkXkcdInfo)) return true;
      ClaudeLinkXkcdInfo in;
      memcpy(&in, p, sizeof(in));
      comic *c = &g->c;
      memset(c, 0, sizeof(*c));
      c->num = in.num; c->latest = in.latest;
      c->w = in.w; c->h = in.h;
      c->year = in.year; c->month = in.month; c->day = in.day;
      memcpy(c->title, in.title, sizeof(c->title));
      c->title[sizeof(c->title) - 1] = 0;
      unsigned alt = in.alt_len;
      if (alt > len - sizeof(in)) alt = len - sizeof(in);
      if (alt > sizeof(c->alt) - 1) alt = sizeof(c->alt) - 1;
      memcpy(c->alt, p + sizeof(in), alt);
      c->alt[alt] = 0;
      g->info = true;
      return true;
    }
    case CLT_RESULT:
      g->done = true;
      return false;
    case CLT_ERR:
      take_err(p, len);
      g->error = g->done = true;
      return false;
    default:
      return true;
  }
}

/* Ask the bridge for comic `num` (0: the latest). True when it has it and
 * g_comic describes it; otherwise g_err says why. */
static bool load_comic(uint32_t num) {
  if (!ensure_awake()) { snprintf(g_err, sizeof(g_err), "The bridge did not answer."); return false; }
  char l1[40];
  if (num) snprintf(l1, sizeof(l1), "Loading xkcd %lu...", (unsigned long)num);
  else snprintf(l1, sizeof(l1), "Loading the latest xkcd...");
  message(l1, NULL, UI_FG);
  static get_ctx g;
  for (int attempt = 0; attempt < 2; attempt++) {
    memset(&g, 0, sizeof(g));
    link_send(CLT_XKCD_GET, &num, sizeof(num));
    link_pump(get_cb, &g, 25000);
    if (g.done) break;
  }
  if (!g.done) { snprintf(g_err, sizeof(g_err), "No answer from the bridge."); return false; }
  if (g.error) return false;
  if (!g.info) { snprintf(g_err, sizeof(g_err), "The bridge sent no comic details."); return false; }
  bridge_ok();
  g_comic = g.c;
  g_have = true;
  return true;
}

/* ---------------- receiving and drawing a JPEG ---------------- */

#define JPEG_CAP (48u * 1024u)
#define CHUNK    CLAUDE_CAM_PREVIEW_CHUNK
#define NCHUNKS  ((JPEG_CAP + CHUNK - 1u) / CHUNK)

static uint8_t g_jpeg[JPEG_CAP];
static bool g_too_big;

typedef struct {
  bool info, done, error;
  ClaudeLinkGalImg img;
  uint8_t have[NCHUNKS];
} recv_ctx;

static void progress_line(uint32_t got, uint32_t total) {
  if (total == 0) return;
  uint16_t w = (uint16_t)(got >= total ? SCR_W : (uint32_t)SCR_W * got / total);
  eadk_display_push_rect_uniform((eadk_rect_t){0, BAR_H - 3, w, 3}, C_SEL);
}

static bool recv_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  recv_ctx *c = cx;
  switch (ty) {
    case CLT_GAL_IMG_INFO:
      if (len < sizeof(ClaudeLinkGalImg)) return true;
      memcpy(&c->img, p, sizeof(c->img));
      if (c->img.jpeg_bytes > JPEG_CAP) {
        g_too_big = true;
        snprintf(g_err, sizeof(g_err), "Image too large (%lu KB).",
                 (unsigned long)(c->img.jpeg_bytes / 1024u));
        c->error = c->done = true;
        return false;
      }
      c->info = true;
      return true;
    case CLT_GAL_IMG_DATA: {
      if (!c->info || len < sizeof(ClaudeLinkCamPreviewData)) return true;
      ClaudeLinkCamPreviewData h;
      memcpy(&h, p, sizeof(h));
      uint32_t n = len - sizeof(h);
      if (h.offset % CHUNK || h.offset + n > c->img.jpeg_bytes) return true;
      memcpy(g_jpeg + h.offset, p + sizeof(h), n);
      c->have[h.offset / CHUNK] = 1;
      progress_line(h.offset + n, c->img.jpeg_bytes);
      return true;
    }
    case CLT_RESULT:
      c->done = true;
      return false;
    case CLT_ERR:
      take_err(p, len);
      c->error = c->done = true;
      return false;
    default:
      return true;
  }
}

/* Ask for a view of the loaded comic and receive it into g_jpeg, asking again
 * for whatever a CRC error dropped. Returns the JPEG length, or 0 (g_err). */
static uint32_t fetch_all(unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                      unsigned ow, unsigned oh, unsigned quality) {
  static recv_ctx c;
  memset(&c, 0, sizeof(c));
  g_too_big = false;
  ClaudeLinkGalView v;
  memset(&v, 0, sizeof(v));
  v.id = CLAUDE_XKCD_VIEW_ID;
  v.src_x = (uint16_t)sx; v.src_y = (uint16_t)sy;
  v.src_w = (uint16_t)sw; v.src_h = (uint16_t)sh;
  v.out_w = (uint16_t)ow; v.out_h = (uint16_t)oh;
  v.quality = (uint8_t)quality;
  for (int attempt = 0; attempt < 4; attempt++) {
    c.done = c.error = false;
    link_send(CLT_GAL_VIEW, &v, sizeof(v));
    link_pump(recv_cb, &c, attempt == 0 ? 8000 : 4000);
    if (c.error) return 0;
    if (!c.info) { link_fast_end(); continue; }   /* nothing came back: ask again */
    uint32_t total = c.img.jpeg_bytes, missing = total;
    for (uint32_t i = 0; i * CHUNK < total; i++)
      if (!c.have[i]) { missing = i * CHUNK; break; }
    bridge_ok();
    if (missing >= total) return total;
    v.resume_offset = missing;        /* the bridge kept this rendering */
    if (attempt == 0) link_fast_lossy();
  }
  snprintf(g_err, sizeof(g_err), "The image did not come through. Check the link.");
  return 0;
}

static uint32_t fetch(unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                      unsigned ow, unsigned oh, unsigned quality) {
  link_fast_begin(2);
  uint32_t n = fetch_all(sx, sy, sw, sh, ow, oh, quality);
  link_fast_end();
  return n;
}

typedef struct {
  const uint8_t *src;
  size_t len, pos;
  int x, y;                           /* where the image goes on screen */
} draw_ctx;

static size_t jd_in(JDEC *jd, uint8_t *buf, size_t n) {
  draw_ctx *d = jd->device;
  if (d->pos + n > d->len) n = d->len - d->pos;
  if (buf) memcpy(buf, d->src + d->pos, n);
  d->pos += n;
  return n;
}

static int jd_out(JDEC *jd, void *bitmap, JRECT *r) {
  draw_ctx *d = jd->device;
  eadk_rect_t rect = {
    (uint16_t)(d->x + r->left), (uint16_t)(d->y + r->top),
    (uint16_t)(r->right - r->left + 1), (uint16_t)(r->bottom - r->top + 1),
  };
  if (rect.x >= SCR_W || rect.y >= SCR_H) return 1;
  if (rect.x + rect.width > SCR_W) return 1;   /* never happens with our sizes */
  if (rect.y + rect.height > SCR_H) rect.height = (uint16_t)(SCR_H - rect.y);
  eadk_display_push_rect(rect, (const eadk_color_t *)bitmap);
  return 1;
}

static bool draw_jpeg(uint32_t len, int x, int y) {
  static uint8_t pool[3600];
  draw_ctx d = { g_jpeg, len, 0, x, y };
  JDEC jd;
  if (jd_prepare(&jd, jd_in, pool, sizeof(pool), &d) != JDR_OK) return false;
  return jd_decomp(&jd, jd_out, 0) == JDR_OK;
}

/* ---------------- the top bar ---------------- */

static int font_h(void) {
  static int h;
  if (!h) { int s = ui_scale(); ui_set_scale(1); h = ui_cell_h(); ui_set_scale(s); }
  return h;
}
static int font_w(void) {
  static int w;
  if (!w) { int s = ui_scale(); ui_set_scale(1); w = ui_cell_w(); ui_set_scale(s); }
  return w;
}

static void text_at(const char *s, int x, int y, eadk_color_t fg, eadk_color_t bg) {
  eadk_display_draw_string(s, (eadk_point_t){(uint16_t)x, (uint16_t)y}, false, fg, bg);
}

/* Characters (not bytes) in a UTF-8 string. */
static unsigned u8_len(const char *s) {
  unsigned n = 0;
  for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
  return n;
}

/* Cut a UTF-8 string to at most `chars` characters, ending in ".." if cut. */
static void u8_fit(char *s, unsigned chars) {
  if (u8_len(s) <= chars) return;
  unsigned n = 0;
  char *p = s;
  for (; *p; p++) {
    if (((unsigned char)*p & 0xC0) != 0x80) {
      if (n == chars - 2) break;
      n++;
    }
  }
  strcpy(p, "..");
}

static void draw_bar(const char *right) {
  eadk_display_push_rect_uniform((eadk_rect_t){0, 0, SCR_W, BAR_H}, C_BAR);
  int y = (BAR_H - font_h()) / 2;
  if (y < 0) y = 0;
  int rw = right ? (int)strlen(right) * font_w() : 0;
  char left[96];
  snprintf(left, sizeof(left), "%lu %s", (unsigned long)g_comic.num, g_comic.title);
  int room = (SCR_W - 12 - (rw ? rw + 10 : 0)) / font_w();
  if (room < 4) room = 4;
  u8_fit(left, (unsigned)room);
  text_at(left, 6, y, C_WHITE, C_BAR);
  if (right) text_at(right, SCR_W - 6 - rw, y, C_BARDIM, C_BAR);
}

/* ---------------- the alt text ---------------- */

static const char *k_month[] = { "", "January", "February", "March", "April", "May", "June",
                                 "July", "August", "September", "October", "November",
                                 "December" };

static char g_text[CLAUDE_LINK_MAX_PAYLOAD + 512];

/* Title, number, date and alt text, scrolling with Up/Down. Any other key
 * goes back to the comic. */
static void show_info(void) {
  UiConsole con;
  ui_console_init(&con, g_text, sizeof(g_text));
  char head[160];
  snprintf(head, sizeof(head), "%s\n\nxkcd %lu, %u %s %u\n\n", g_comic.title,
           (unsigned long)g_comic.num, g_comic.day,
           g_comic.month <= 12 ? k_month[g_comic.month] : "", g_comic.year);
  ui_console_append(&con, head, strlen(head));
  ui_console_append(&con, g_comic.alt, strlen(g_comic.alt));
  static const char keys[] =
    "\n\n\n< > previous / next\n+ - zoom, arrows move\nUp: latest  Down: random\n"
    "0-9: go to a number";
  ui_console_append(&con, keys, sizeof(keys) - 1);
  con.top_line = 0;
  con.follow = false;
  con.footer = "Back: comic  Up/Down: more";
  ui_set_scale(1);                    /* small text: the alt text can be long */
  for (;;) {
    ui_console_render(&con, "xkcd");
    int32_t t = 600000;
    eadk_event_t e = eadk_event_get(&t);
    if (t <= 0) { ui_set_scale(2); return; }
    if (e == eadk_event_up || e == eadk_event_down) { ui_console_handle(&con, e); continue; }
    ui_set_scale(2);
    return;
  }
}

/* ---------------- the viewer ---------------- */

/* Scales are screen pixels per comic pixel, in thousandths. */
#define MAX_ZOOMS 12
static unsigned g_scale[MAX_ZOOMS];
static unsigned g_nzoom;

static void plan_zooms(void) {
  unsigned w = g_comic.w ? g_comic.w : 1, h = g_comic.h ? g_comic.h : 1;
  unsigned sx = VIEW_W * 1000u / w, sy = VIEW_H * 1000u / h;
  unsigned fit = sx < sy ? sx : sy;
  if (fit > 2000) fit = 2000;         /* do not blow tiny comics up past 2x */
  if (fit == 0) fit = 1;
  /* Filling the screen's width (a tall comic) or height (a wide one) comes
   * next: that is how a long comic reads best. Then about 1.5x per step, up
   * to the comic's own pixels. */
  unsigned fill = sx > sy ? sx : sy;
  if (fill > 1500) fill = 1500;
  g_nzoom = 0;
  g_scale[g_nzoom++] = fit;
  unsigned s = fit;
  if (fill * 100 > fit * 115) g_scale[g_nzoom++] = s = fill;
  while (s < 1000 && g_nzoom < MAX_ZOOMS) {
    s = s * 3 / 2;
    if (s > 1000 && s < 1300) s = 1000;
    if (s > 1500) s = 1500;
    g_scale[g_nzoom++] = s;
  }
}

/* Number of the comic to show, or 0 if the user gave up. */
static uint32_t ask_number(int first_digit) {
  char buf[8] = { 0 };
  if (first_digit >= 0) { buf[0] = (char)('0' + first_digit); buf[1] = 0; }
  ui_set_scale(2);
  if (!ui_input_line("Go to xkcd number", buf, sizeof(buf), false)) return 0;
  return (uint32_t)strtoul(buf, NULL, 10);
}

static uint32_t random_num(void) {
  uint32_t latest = g_comic.latest ? g_comic.latest : g_comic.num;
  if (latest < 2) return 1;
  uint32_t n;
  do n = 1 + eadk_random() % latest; while (n == 404 || n == g_comic.num);
  return n;
}

static int digit_of(eadk_event_t e) {
  switch (e) {
    case eadk_event_zero: return 0;  case eadk_event_one: return 1;
    case eadk_event_two: return 2;   case eadk_event_three: return 3;
    case eadk_event_four: return 4;  case eadk_event_five: return 5;
    case eadk_event_six: return 6;   case eadk_event_seven: return 7;
    case eadk_event_eight: return 8; case eadk_event_nine: return 9;
    default: return -1;
  }
}

/* Load comic `num`. Moving with `dir` (+1 / -1), steps over the missing 404
 * and over comics that can't be shown here (animations, interactive ones).
 * If it fails, the comic shown before stays (the viewer reloads it on the
 * bridge if the bridge dropped it). */
static bool go_to(uint32_t num, int dir) {
  for (int tries = 0; tries < (dir ? 4 : 1); tries++) {
    if (num == 404 && dir) num = (uint32_t)((int32_t)num + dir);
    if (num == 0 || (dir > 0 && g_comic.latest && num > g_comic.latest)) break;
    if (load_comic(num)) return true;
    message(dir ? "Skipping this one." : "Could not load the comic.", g_err, UI_ACCENT);
    wait_key(dir ? 1500 : 4000);
    num = (uint32_t)((int32_t)num + dir);
  }
  return false;
}

static void viewer(void) {
  unsigned zoom = 0;
  unsigned cx = 0, cy = 0;            /* centre of the view, comic pixels */
  uint32_t shown = 0;                 /* comic the zoom plan is for */
  bool reload = true;

  for (;;) {
    if (shown != g_comic.num) {
      plan_zooms();
      zoom = 0;
      cx = g_comic.w / 2; cy = g_comic.h / 2;
      shown = g_comic.num;
      reload = true;
    }
    unsigned s = g_scale[zoom];
    /* What part of the comic fits on screen at this scale. */
    unsigned ow = (unsigned)((g_comic.w * s + 500) / 1000);
    unsigned oh = (unsigned)((g_comic.h * s + 500) / 1000);
    if (ow > VIEW_W) ow = VIEW_W;
    if (oh > VIEW_H) oh = VIEW_H;
    if (ow == 0) ow = 1;
    if (oh == 0) oh = 1;
    unsigned sw = ow * 1000u / s, sh = oh * 1000u / s;
    /* The whole width (height) when it fits, so rounding never cuts a pixel. */
    if (sw > g_comic.w || (g_comic.w * s + 500) / 1000 <= VIEW_W) sw = g_comic.w;
    if (sh > g_comic.h || (g_comic.h * s + 500) / 1000 <= VIEW_H) sh = g_comic.h;
    if (cx < sw / 2) cx = sw / 2;
    if (cy < sh / 2) cy = sh / 2;
    if (cx > g_comic.w - sw / 2) cx = g_comic.w - sw / 2;
    if (cy > g_comic.h - sh / 2) cy = g_comic.h - sh / 2;
    unsigned x0 = cx - sw / 2, y0 = cy - sh / 2;

    if (reload) {
      reload = false;
      if (!ensure_awake()) return;
      char right[16];
      if (g_nzoom > 1 && zoom) snprintf(right, sizeof(right), "%u/%u", zoom + 1, g_nzoom);
      else right[0] = 0;
      draw_bar(right[0] ? right : NULL);
      uint32_t len = fetch(x0, y0, sw, sh, ow, oh, 0);
      if (!len && g_too_big) len = fetch(x0, y0, sw, sh, ow, oh, 45);
      if (!len && !g_too_big) {
        /* The bridge no longer holds this comic: it went to sleep, or a
         * failed load dropped it. Load it again and retry once. */
        uint32_t num = g_comic.num;
        if (!load_comic(num) || g_comic.num != num) {
          message("Could not show the comic.", g_err, UI_ACCENT);
          wait_key(4000);
          return;
        }
        draw_bar(right[0] ? right : NULL);
        len = fetch(x0, y0, sw, sh, ow, oh, 0);
      }
      if (!len) {
        message("Could not show the comic.", g_err, UI_ACCENT);
        wait_key(4000);
        return;
      }
      int px = (VIEW_W - (int)ow) / 2, py = VIEW_Y + (VIEW_H - (int)oh) / 2;
      /* Paper around the image, then the image. */
      eadk_display_push_rect_uniform((eadk_rect_t){0, VIEW_Y, VIEW_W, (uint16_t)(py - VIEW_Y)}, C_PAPER);
      eadk_display_push_rect_uniform((eadk_rect_t){0, (uint16_t)(py + oh), VIEW_W,
                                                   (uint16_t)(SCR_H - py - oh)}, C_PAPER);
      eadk_display_push_rect_uniform((eadk_rect_t){0, (uint16_t)py, (uint16_t)px, (uint16_t)oh}, C_PAPER);
      eadk_display_push_rect_uniform((eadk_rect_t){(uint16_t)(px + ow), (uint16_t)py,
                                                   (uint16_t)(VIEW_W - px - ow), (uint16_t)oh}, C_PAPER);
      draw_bar(right[0] ? right : NULL);   /* clears the progress line */
      if (!draw_jpeg(len, px, py)) {
        message("Could not decode the comic.", NULL, UI_ACCENT);
        wait_key(3000);
        return;
      }
    }

    int32_t t = 600000;
    eadk_event_t e = eadk_event_get(&t);
    if (t <= 0) return;
    unsigned step_x = sw / 2, step_y = sh / 2;
    int d = digit_of(e);
    if (d >= 0) {
      uint32_t n = ask_number(d);
      if (n && n != g_comic.num) go_to(n, 0);
      reload = true;
      continue;
    }
    switch (e) {
      case eadk_event_plus:
        if (zoom + 1 < g_nzoom) {
          if (zoom == 0) { cx = 0; cy = 0; }   /* start reading at the top left */
          zoom++;
          reload = true;
        }
        break;
      case eadk_event_minus:
        if (zoom > 0) { zoom--; reload = true; }
        break;
      case eadk_event_back:
        if (zoom == 0) return;
        zoom--; reload = true;
        break;
      case eadk_event_ok: case eadk_event_exe:
        show_info();
        reload = true;
        break;
      case eadk_event_left:
        if (zoom == 0) {
          if (g_comic.num > 1) { go_to(g_comic.num - 1, -1); reload = true; }
        } else if (x0 > 0) { cx = cx > step_x ? cx - step_x : 0; reload = true; }
        break;
      case eadk_event_right:
        if (zoom == 0) {
          if (!g_comic.latest || g_comic.num < g_comic.latest) { go_to(g_comic.num + 1, 1); reload = true; }
        } else if (x0 + sw < g_comic.w) { cx += step_x; reload = true; }
        break;
      case eadk_event_up:
        if (zoom == 0) {
          if (g_comic.num != g_comic.latest) { go_to(0, 0); reload = true; }
        } else if (y0 > 0) { cy = cy > step_y ? cy - step_y : 0; reload = true; }
        break;
      case eadk_event_down:
        if (zoom == 0) { go_to(random_num(), 1); reload = true; }
        else if (y0 + sh < g_comic.h) { cy += step_y; reload = true; }
        break;
      default:
        break;
    }
  }
}

/* ---------------- main ---------------- */

int main(int argc, char *argv[]) {
  (void)argc; (void)argv;
  ui_set_scale(2);
  if (!uart_present()) {
    message("The bridge link is not up.",
            "Install the bridge bootloader (see the project README), then try again.",
            UI_ACCENT);
    wait_key(10000);
    return 0;
  }
  if (!load_comic(0)) {
    message("Could not load xkcd.", g_err, UI_ACCENT);
    ui_status("Is the bridge on Wi-Fi?", UI_DIM);
    wait_key(10000);
    return 0;
  }
  viewer();
  link_bye();
  return 0;
}
