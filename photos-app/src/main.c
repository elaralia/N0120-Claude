/* Photos — browse the photos saved on the Claude bridge (Stamp-S3Bat).
 *
 * Every photo taken with the Claude app's "Take photo" is kept on the bridge
 * (see esp32/main/gallery.c). This app shows them:
 *
 *   gallery: 3x2 thumbnails a page. Arrows move, OK/EXE opens a photo,
 *            Backspace deletes it, Back quits.
 *   viewer:  the photo fills the screen. + / - (or OK / Back) zoom through
 *            fit, 2x and 5x (5x shows the photo's own pixels); arrows pan
 *            when zoomed, or go to the previous / next photo when not.
 *            Backspace deletes, Back at fit returns to the gallery.
 *
 * The bridge sends every image as a JPEG already sized for its place on the
 * screen (a thumbnail, or a 320x240 view of any part of the photo), and this
 * app decodes it with TJpgDec straight onto the display. A full screen is
 * about 15 KB, under two seconds on the link.
 */
#include <eadk.h>
#include <stdio.h>
#include <string.h>

#include "link.h"
#include "uart.h"
#include "ui.h"
#include "tjpgd.h"

const char eadk_app_name[] __attribute__((section(".rodata.eadk_app_name"))) = "Photos";
const uint32_t eadk_api_level __attribute__((section(".rodata.eadk_api_level"))) = 0;

#define SCR_W EADK_SCREEN_WIDTH
#define SCR_H EADK_SCREEN_HEIGHT

static const eadk_color_t C_BLACK = 0x0000;
static const eadk_color_t C_WHITE = 0xFFFF;
static const eadk_color_t C_BAR   = 0x2104;   /* dark grey */
static const eadk_color_t C_SEL   = 0xFD20;   /* orange */
static const eadk_color_t C_DIM   = 0x8410;

/* ---------------- messages ---------------- */

static void message(const char *l1, const char *l2, eadk_color_t c) {
  ui_set_scale(2);
  ui_clear();
  ui_title("Photos");
  int row = ui_para(2, l1, c) + 1;
  if (l2) ui_para(row, l2, UI_DIM);
}

static void wait_key(int32_t ms) {
  int32_t t = ms;
  eadk_event_get(&t);
}

/* The bridge deep-sleeps after a couple of minutes without a frame from us,
 * and the frame that wakes it is lost. So after a quiet minute, ping it first
 * and keep pinging until it answers. False if it never did or the user gave
 * up; *shown says a full-screen message replaced what was on screen. */
static uint64_t g_last_ok;
static bool g_ever_ok;

static void bridge_ok(void) { g_last_ok = eadk_timing_millis(); g_ever_ok = true; }

static bool ensure_awake(bool *shown) {
  if (shown) *shown = false;
  if (g_ever_ok && eadk_timing_millis() - g_last_ok < 60000) return true;
  if (link_handshake(300)) { bridge_ok(); return true; }
  if (shown) *shown = true;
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

/* ---------------- photo list ---------------- */

#define MAX_IDS 800
static uint32_t g_ids[MAX_IDS];       /* newest first */
static unsigned g_count;
static char g_err[96];

typedef struct {
  bool done, error;
  ClaudeLinkGalInfo info;
  unsigned got;
} list_ctx;

static void take_err(const uint8_t *p, uint16_t len) {
  ClaudeLinkErr er;
  memset(&er, 0, sizeof(er));
  memcpy(&er, p, sizeof(er) < len ? sizeof(er) : len);
  er.msg[sizeof(er.msg) - 1] = 0;
  snprintf(g_err, sizeof(g_err), "%s", er.msg[0] ? er.msg : "bridge error");
}

static bool list_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  list_ctx *c = cx;
  if (ty == CLT_GAL_INFO && len >= sizeof(ClaudeLinkGalInfo)) {
    memcpy(&c->info, p, sizeof(c->info));
    unsigned n = c->info.n;
    if (sizeof(ClaudeLinkGalInfo) + n * 4u > len) n = (len - sizeof(ClaudeLinkGalInfo)) / 4u;
    for (unsigned i = 0; i < n && c->info.first + i < MAX_IDS; i++)
      memcpy(&g_ids[c->info.first + i], p + sizeof(ClaudeLinkGalInfo) + 4u * i, 4);
    c->got = n;
    c->done = true;
    return false;
  }
  if (ty == CLT_ERR) { take_err(p, len); c->error = c->done = true; return false; }
  return true;
}

static bool load_list(void) {
  g_count = 0;
  for (unsigned first = 0;;) {
    ClaudeLinkGalListReq rq = { (uint16_t)first, (uint16_t)CLAUDE_GAL_MAX_IDS };
    list_ctx c;
    memset(&c, 0, sizeof(c));
    link_send(CLT_GAL_LIST, &rq, sizeof(rq));
    link_pump(list_cb, &c, 3000);
    if (!c.done) { snprintf(g_err, sizeof(g_err), "No answer from the bridge."); return false; }
    if (c.error) return false;
    g_count = c.info.count < MAX_IDS ? c.info.count : MAX_IDS;
    first += c.got;
    bridge_ok();
    if (c.got == 0 || first >= g_count) return true;
  }
}

/* ---------------- receiving and drawing a JPEG ---------------- */

#define JPEG_CAP (48u * 1024u)
#define CHUNK    CLAUDE_CAM_PREVIEW_CHUNK
#define NCHUNKS  ((JPEG_CAP + CHUNK - 1u) / CHUNK)

static uint8_t g_jpeg[JPEG_CAP];

typedef struct {
  bool info, done, error;
  ClaudeLinkGalImg img;
  uint8_t have[NCHUNKS];
  bool progress;                      /* draw a progress line at the bottom */
} recv_ctx;

static void progress_line(uint32_t got, uint32_t total) {
  if (total == 0) return;
  uint16_t w = (uint16_t)(got >= total ? SCR_W : (uint32_t)SCR_W * got / total);
  eadk_display_push_rect_uniform((eadk_rect_t){0, SCR_H - 3, w, 3}, C_SEL);
}

static bool recv_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  recv_ctx *c = cx;
  switch (ty) {
    case CLT_GAL_IMG_INFO:
      if (len < sizeof(ClaudeLinkGalImg)) return true;
      memcpy(&c->img, p, sizeof(c->img));
      if (c->img.jpeg_bytes > JPEG_CAP) {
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
      if (c->progress) progress_line(h.offset + n, c->img.jpeg_bytes);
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

/* Ask for a rendering of photo `id` and receive it into g_jpeg, asking again
 * for whatever a CRC error dropped. Returns the JPEG length, or 0 (g_err). */
static uint32_t fetch_all(uint32_t id, unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                      unsigned ow, unsigned oh, bool progress, ClaudeLinkGalImg *img) {
  static recv_ctx c;
  memset(&c, 0, sizeof(c));
  c.progress = progress;
  ClaudeLinkGalView v;
  memset(&v, 0, sizeof(v));
  v.id = id;
  v.src_x = (uint16_t)sx; v.src_y = (uint16_t)sy;
  v.src_w = (uint16_t)sw; v.src_h = (uint16_t)sh;
  v.out_w = (uint16_t)ow; v.out_h = (uint16_t)oh;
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
    if (missing >= total) {
      if (img) *img = c.img;
      return total;
    }
    v.resume_offset = missing;        /* the bridge kept this rendering */
    if (attempt == 0) link_fast_lossy();
  }
  snprintf(g_err, sizeof(g_err), "The image did not come through. Check the link.");
  return 0;
}

static uint32_t fetch(uint32_t id, unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                      unsigned ow, unsigned oh, bool progress, ClaudeLinkGalImg *img) {
  link_fast_begin(2);
  uint32_t n = fetch_all(id, sx, sy, sw, sh, ow, oh, progress, img);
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

/* ---------------- gallery ---------------- */

#define TH_W   96
#define TH_H   72
#define COLS   3
#define ROWS   2
#define PER_PAGE (COLS * ROWS)
#define BAR_H  26

static int cell_x(int i) { return 8 + (i % COLS) * (TH_W + 8); }
static int cell_y(int i) { return BAR_H + 10 + (i / COLS) * (TH_H + 34); }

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

static void draw_bar(const char *left, const char *right) {
  eadk_display_push_rect_uniform((eadk_rect_t){0, 0, SCR_W, BAR_H}, C_BAR);
  int y = (BAR_H - font_h()) / 2;
  if (y < 0) y = 0;
  text_at(left, 6, y, C_WHITE, C_BAR);
  if (right) text_at(right, SCR_W - 6 - (int)strlen(right) * font_w(), y, C_WHITE, C_BAR);
}

static void draw_frame(int i, eadk_color_t c) {
  int x = cell_x(i) - 3, y = cell_y(i) - 3;
  eadk_display_push_rect_uniform((eadk_rect_t){(uint16_t)x, (uint16_t)y, TH_W + 6, 3}, c);
  eadk_display_push_rect_uniform((eadk_rect_t){(uint16_t)x, (uint16_t)(y + TH_H + 3), TH_W + 6, 3}, c);
  eadk_display_push_rect_uniform((eadk_rect_t){(uint16_t)x, (uint16_t)y, 3, TH_H + 6}, c);
  eadk_display_push_rect_uniform((eadk_rect_t){(uint16_t)(x + TH_W + 3), (uint16_t)y, 3, TH_H + 6}, c);
}

static void draw_label(int i, unsigned index) {
  char s[12];
  snprintf(s, sizeof(s), "%u", index + 1);
  int x = cell_x(i) + (TH_W - (int)strlen(s) * font_w()) / 2;
  text_at(s, x, cell_y(i) + TH_H + 5, C_DIM, C_BLACK);
}

/* Thumbnails of the page on screen, kept so the gallery redraws at once. */
#define TH_CACHE 2048u
static uint8_t  g_th[PER_PAGE][TH_CACHE * 3];
static uint32_t g_th_len[PER_PAGE];
static uint32_t g_th_id[PER_PAGE];

static void draw_thumb(int i, uint32_t id) {
  uint32_t len = 0;
  if (g_th_id[i] == id && g_th_len[i]) {
    memcpy(g_jpeg, g_th[i], g_th_len[i]);
    len = g_th_len[i];
  } else {
    len = fetch(id, 0, 0, 0, 0, TH_W, TH_H, false, NULL);
    if (len && len <= sizeof(g_th[i])) {
      memcpy(g_th[i], g_jpeg, len);
      g_th_len[i] = len;
      g_th_id[i] = id;
    }
  }
  if (!len || !draw_jpeg(len, cell_x(i), cell_y(i))) {
    eadk_display_push_rect_uniform((eadk_rect_t){(uint16_t)cell_x(i), (uint16_t)cell_y(i), TH_W, TH_H}, C_BAR);
    text_at("?", cell_x(i) + TH_W / 2 - font_w() / 2, cell_y(i) + TH_H / 2 - font_h() / 2, C_WHITE, C_BAR);
  }
}

static void draw_gallery_chrome(unsigned page) {
  eadk_display_push_rect_uniform(eadk_screen_rect, C_BLACK);
  char left[24], right[24];
  snprintf(left, sizeof(left), "Photos (%u)", g_count);
  unsigned pages = (g_count + PER_PAGE - 1) / PER_PAGE;
  snprintf(right, sizeof(right), "%u/%u", page + 1, pages ? pages : 1);
  draw_bar(left, right);
}

static bool confirm_delete(void) {
  eadk_rect_t box = { 20, SCR_H / 2 - 40, SCR_W - 40, 80 };
  eadk_display_push_rect_uniform(box, C_BAR);
  text_at("Delete this photo?", box.x + 12, box.y + 10, C_WHITE, C_BAR);
  text_at("OK: delete  Back: keep", box.x + 12, box.y + 14 + font_h(), C_DIM, C_BAR);
  for (;;) {
    int32_t t = 60000;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_ok || e == eadk_event_exe) return true;
    if (e == eadk_event_back || t <= 0) return false;
  }
}

typedef struct { bool done, ok; } del_ctx;

static bool del_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  del_ctx *r = cx;
  if (ty == CLT_RESULT) { r->done = r->ok = true; return false; }
  if (ty == CLT_ERR) { take_err(p, len); r->done = true; return false; }
  return true;
}

static bool delete_photo(unsigned index) {
  if (!ensure_awake(NULL)) { snprintf(g_err, sizeof(g_err), "The bridge did not answer."); return false; }
  uint32_t id = g_ids[index];
  del_ctx r = { false, false };
  link_send(CLT_GAL_DELETE, &id, sizeof(id));
  link_pump(del_cb, &r, 3000);
  if (!r.done) snprintf(g_err, sizeof(g_err), "No answer from the bridge.");
  if (!r.ok) return false;
  memmove(&g_ids[index], &g_ids[index + 1], (g_count - index - 1) * sizeof(uint32_t));
  g_count--;
  for (int i = 0; i < PER_PAGE; i++) if (g_th_id[i] == id) g_th_len[i] = 0;
  return true;
}

/* ---------------- viewer ---------------- */

static const unsigned k_zoom[] = { 1, 2, 5 };   /* photo pixels per screen pixel: 5, 2.5, 1 */
#define NZOOM 3

/* Show photos from `index` on; returns the index to select in the gallery. */
static unsigned viewer(unsigned index) {
  unsigned zoom = 0;
  unsigned pw = 1600, ph = 1200;      /* updated from the bridge's answer */
  unsigned cx = pw / 2, cy = ph / 2;  /* centre of the view, photo pixels */
  bool reload = true;

  for (;;) {
    if (index >= g_count) return g_count ? g_count - 1 : 0;
    unsigned sw = pw / k_zoom[zoom], sh = ph / k_zoom[zoom];
    if (cx < sw / 2) cx = sw / 2;
    if (cy < sh / 2) cy = sh / 2;
    if (cx > pw - sw / 2) cx = pw - sw / 2;
    if (cy > ph - sh / 2) cy = ph - sh / 2;

    if (reload) {
      if (!ensure_awake(NULL)) return index;
      eadk_display_push_rect_uniform((eadk_rect_t){0, SCR_H - 3, SCR_W, 3}, C_BAR);
      ClaudeLinkGalImg img;
      uint32_t len = zoom == 0
        ? fetch(g_ids[index], 0, 0, 0, 0, SCR_W, SCR_H, true, &img)
        : fetch(g_ids[index], cx - sw / 2, cy - sh / 2, sw, sh, SCR_W, SCR_H, true, &img);
      if (!len) {
        message("Could not load the photo.", g_err, UI_ACCENT);
        wait_key(3000);
        return index;
      }
      if (img.photo_w && img.photo_h && (img.photo_w != pw || img.photo_h != ph)) {
        pw = img.photo_w; ph = img.photo_h;
        cx = pw / 2; cy = ph / 2;
        if (zoom) continue;           /* the view was computed for another size */
      }
      if (!draw_jpeg(len, 0, 0)) {
        message("Could not decode the photo.", NULL, UI_ACCENT);
        wait_key(3000);
        return index;
      }
      reload = false;
    }

    int32_t t = 600000;
    eadk_event_t e = eadk_event_get(&t);
    if (t <= 0) return index;
    unsigned step_x = sw / 3, step_y = sh / 3;
    switch (e) {
      case eadk_event_plus: case eadk_event_ok: case eadk_event_exe:
        if (zoom + 1 < NZOOM) { zoom++; reload = true; }
        break;
      case eadk_event_minus:
        if (zoom > 0) { zoom--; reload = true; }
        break;
      case eadk_event_back:
        if (zoom == 0) return index;
        zoom--; reload = true;
        break;
      case eadk_event_left:
        if (zoom == 0) { if (index > 0) { index--; reload = true; } }
        else if (cx > sw / 2) { cx = cx > step_x ? cx - step_x : 0; reload = true; }
        break;
      case eadk_event_right:
        if (zoom == 0) { if (index + 1 < g_count) { index++; reload = true; } }
        else if (cx < pw - sw / 2) { cx += step_x; reload = true; }
        break;
      case eadk_event_up:
        if (zoom && cy > sh / 2) { cy = cy > step_y ? cy - step_y : 0; reload = true; }
        break;
      case eadk_event_down:
        if (zoom && cy < ph - sh / 2) { cy += step_y; reload = true; }
        break;
      case eadk_event_backspace:
        if (confirm_delete()) {
          if (!delete_photo(index)) {
            message("Could not delete the photo.", g_err, UI_ACCENT);
            wait_key(3000);
            return index;
          }
          if (g_count == 0) return 0;
          if (index >= g_count) index = g_count - 1;
          zoom = 0;
        }
        reload = true;
        break;
      default:
        break;
    }
  }
}

/* ---------------- main ---------------- */

/* Thumbnails load one at a time, with a look at the keyboard after each, so
 * every key works while a page is still filling in. */
static void gallery(void) {
  unsigned sel = 0, page = (unsigned)-1, filled = 0;
  for (;;) {
    if (g_count == 0) {
      message("No photos yet.",
              "Take one in the Claude app (Take photo). Every photo is saved here.",
              UI_FG);
      wait_key(600000);
      return;
    }
    if (sel >= g_count) sel = g_count - 1;
    unsigned first;
    if (sel / PER_PAGE != page) {
      page = sel / PER_PAGE;
      first = page * PER_PAGE;
      draw_gallery_chrome(page);
      for (int i = 0; i < PER_PAGE && first + i < g_count; i++) draw_label(i, first + i);
      draw_frame((int)(sel - first), C_SEL);
      filled = 0;
    }
    first = page * PER_PAGE;
    unsigned on_page = g_count - first < PER_PAGE ? g_count - first : PER_PAGE;

    int32_t t = 600000;
    bool polling = false;
    if (filled < on_page) {
      bool shown;
      if (!ensure_awake(&shown)) return;
      if (shown) { page = (unsigned)-1; continue; }   /* the message covered the page */
      draw_thumb((int)filled, g_ids[first + filled]);
      filled++;
#ifdef PHOTOS_NO_KEY_POLL           /* simulator screenshots: fill the page first */
      continue;
#endif
      t = 1;
      polling = true;
    }
    eadk_event_t e = eadk_event_get(&t);
    if (t <= 0) {                     /* no key */
      if (polling) continue;          /* keep filling the page */
      return;                         /* 10 minutes idle */
    }

    unsigned old = sel;
    switch (e) {
      case eadk_event_back: return;
      case eadk_event_right: if (sel + 1 < g_count) sel++; break;
      case eadk_event_left:  if (sel > 0) sel--; break;
      case eadk_event_down:
        if (sel + COLS < g_count) sel += COLS;
        else if (sel / PER_PAGE + 1 < (g_count + PER_PAGE - 1) / PER_PAGE) sel = g_count - 1;
        break;
      case eadk_event_up:    if (sel >= COLS) sel -= COLS; break;
      case eadk_event_ok: case eadk_event_exe:
        sel = viewer(sel);
        page = (unsigned)-1;           /* redraw the page */
        continue;
      case eadk_event_backspace:
        if (confirm_delete() && !delete_photo(sel)) {
          message("Could not delete the photo.", g_err, UI_ACCENT);
          wait_key(3000);
        }
        page = (unsigned)-1;
        continue;
      default: break;
    }
    if (sel != old && sel / PER_PAGE == page) {
      draw_frame((int)(old - first), C_BLACK);
      draw_frame((int)(sel - first), C_SEL);
    }
  }
}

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
  if (!ensure_awake(NULL)) return 0;
  message("Loading photos...", NULL, UI_FG);
  if (!load_list()) {
    message("Could not list the photos.", g_err, UI_ACCENT);
    wait_key(10000);
    return 0;
  }
  gallery();
  link_bye();
  return 0;
}
