/* claude_link.h — Wire protocol shared by the NumWorks N0120 app and the
 * Raspberry Pi Pico W firmware.
 *
 * This single header is the source of truth for the UART link framing and the
 * message set. It is compiled by BOTH sides:
 *   - numworks-app/  (arm-none-eabi-gcc, EADK external app)
 *   - pico/          (pico-sdk, Pico W firmware)
 *
 * Link layer
 * ----------
 * The physical link is a plain 3.3V/2.8V-tolerant UART, 8N1. Both sides frame
 * messages so that a byte stream can be resynchronised after noise or a reset.
 *
 * Frame on the wire:
 *   +------+------+--------+---------+------------------+--------+
 *   | 0x7E | TYPE | LEN_LO | LEN_HI  | PAYLOAD (LEN B)  | CRC16  |
 *   +------+------+--------+---------+------------------+--------+
 *     SOF    u8     u16 little-endian   bytes             u16 LE
 *
 *   SOF   : start-of-frame marker 0x7E.
 *   TYPE  : one of enum ClaudeLinkType.
 *   LEN   : payload length, 0..CLAUDE_LINK_MAX_PAYLOAD.
 *   CRC16 : CRC-16/CCITT-FALSE over TYPE, LEN_LO, LEN_HI and PAYLOAD.
 *
 * Any 0x7E byte inside TYPE/LEN/PAYLOAD/CRC is NOT escaped; instead the reader
 * treats 0x7E as "possible start of frame" only when it is not currently inside
 * a frame whose length it already knows. Because LEN is bounded and the CRC is
 * checked, a false SOF inside payload simply yields a CRC failure and the reader
 * resynchronises on the next real SOF. This keeps both encoders trivial, which
 * matters on the calculator side where we poll registers by hand.
 *
 * Message flow
 * ------------
 * The calculator is always the initiator (host); the Pico is the responder.
 * Every request from the calculator is answered by zero or more STREAM frames
 * and exactly one terminal frame (OK/RESULT or ERR). HELLO/PING may be sent by
 * either side at any time.
 */

#ifndef CLAUDE_LINK_H
#define CLAUDE_LINK_H

#include <stdint.h>
#include <stddef.h>

#define CLAUDE_LINK_SOF            0x7Eu
#define CLAUDE_LINK_MAX_PAYLOAD    512u
/* Full frame = SOF(1) + TYPE(1) + LEN(2) + PAYLOAD + CRC(2). */
#define CLAUDE_LINK_MAX_FRAME      (CLAUDE_LINK_MAX_PAYLOAD + 6u)

/* Protocol version. Bumped on any breaking change to the message set. Exchanged
 * in HELLO so the two sides can refuse to talk if mismatched. */
#define CLAUDE_LINK_VERSION        2u   /* v2: camera messages + attach_image */

typedef enum {
  /* --- Session / liveness (either direction) --- */
  CLT_HELLO        = 0x01, /* payload: ClaudeLinkHello */
  CLT_PING         = 0x02, /* payload: none */
  CLT_PONG         = 0x03, /* payload: none */

  /* --- Wi-Fi control (calculator -> Pico) --- */
  CLT_WIFI_SCAN    = 0x10, /* payload: none */
  CLT_WIFI_CONNECT = 0x11, /* payload: ClaudeLinkWifiConnect */
  CLT_WIFI_STATUS  = 0x12, /* payload: none; answered by WIFI_STATE */
  CLT_WIFI_FORGET  = 0x13, /* payload: none; drop stored credentials */

  /* --- Claude API (calculator -> Pico) --- */
  CLT_API_KEY_SET  = 0x20, /* payload: raw UTF-8 API key bytes */
  CLT_API_REQUEST  = 0x21, /* payload: ClaudeLinkApiRequest header + prompt */
  CLT_API_CANCEL   = 0x22, /* payload: none */

  /* --- Camera (calculator -> Pico). Only acted on by WITH_CAMERA firmware;
   *     other firmware answers CLT_ERR/CLE_CAMERA. --- */
  CLT_CAM_CAPTURE  = 0x23, /* payload: optional ClaudeLinkCamReq. Answered by
                            * CLT_LOG*, CLT_CAM_PREVIEW_INFO, CLT_CAM_PREVIEW_DATA*,
                            * then terminal CLT_RESULT (total_text_bytes = JPEG
                            * bytes held) or CLT_ERR. */
  CLT_CAM_DISCARD  = 0x24, /* payload: none; drop any held image. -> CLT_RESULT */

  /* --- Photo gallery (calculator -> bridge). Photos are saved on the bridge
   *     when taken; only firmware built WITH_GALLERY (the Stamp) acts on
   *     these, others answer CLT_ERR/CLE_CAMERA. --- */
  CLT_GAL_LIST     = 0x25, /* payload: ClaudeLinkGalListReq. -> CLT_GAL_INFO */
  CLT_GAL_VIEW     = 0x26, /* payload: ClaudeLinkGalView. -> CLT_GAL_IMG_INFO,
                            * CLT_GAL_IMG_DATA*, then CLT_RESULT, or CLT_ERR */
  CLT_GAL_DELETE   = 0x27, /* payload: uint32_t id. -> CLT_RESULT or CLT_ERR */

  /* --- xkcd (calculator -> bridge; WITH_XKCD firmware, the Stamp) --- */
  CLT_XKCD_GET     = 0x28, /* payload: uint32_t comic number, 0 = the latest.
                            * The bridge downloads and decodes it, then answers
                            * CLT_LOG* (progress), CLT_XKCD_INFO and CLT_RESULT,
                            * or CLT_ERR. It is then shown with CLT_GAL_VIEW and
                            * id CLAUDE_XKCD_VIEW_ID. */

  /* --- Responses (Pico -> calculator) --- */
  CLT_WIFI_AP      = 0x30, /* streamed: ClaudeLinkWifiAp, one per network */
  CLT_WIFI_STATE   = 0x31, /* payload: ClaudeLinkWifiState */
  CLT_STREAM       = 0x40, /* payload: raw UTF-8 text chunk of the reply */
  CLT_RESULT       = 0x41, /* payload: ClaudeLinkResult, terminal success */
  CLT_ERR          = 0x42, /* payload: ClaudeLinkErr, terminal failure */
  CLT_LOG          = 0x43, /* payload: UTF-8 debug text, advisory only */
  CLT_CAM_PREVIEW_INFO = 0x44, /* payload: ClaudeLinkCamPreview */
  CLT_CAM_PREVIEW_DATA = 0x45, /* payload: ClaudeLinkCamPreviewData header +
                                * up to CLAUDE_CAM_PREVIEW_CHUNK preview bytes */
  CLT_GAL_INFO     = 0x46, /* payload: ClaudeLinkGalInfo + uint32_t ids[n] */
  CLT_GAL_IMG_INFO = 0x47, /* payload: ClaudeLinkGalImg */
  CLT_GAL_IMG_DATA = 0x48, /* payload: ClaudeLinkCamPreviewData header + JPEG bytes */
  CLT_XKCD_INFO    = 0x49, /* payload: ClaudeLinkXkcdInfo + alt_len bytes of alt text */

  /* --- Web requests made by the calculator (CLF_WEB; the Stamp) ---
   * The calculator writes the whole request (URL, headers, body); the bridge
   * adds only Wi-Fi and TLS. See "Web requests" below. */
  CLT_WEB_OPEN     = 0x50, /* payload: ClaudeLinkWebOpen. -> RESULT or ERR */
  CLT_WEB_PUT      = 0x51, /* payload: uint32_t offset + bytes of the request */
  CLT_WEB_SEND     = 0x52, /* payload: none. -> CLT_WEB_NEED if part of the
                            * request is missing; else the reply, by `sink`,
                            * then CLT_RESULT or CLT_ERR */
  CLT_WEB_READ     = 0x53, /* payload: ClaudeLinkWebRead: part of the held
                            * reply. -> CLT_WEB_BODY*, CLT_RESULT */
  CLT_WEB_JSON     = 0x54, /* payload: paths into the held JSON reply, one a
                            * line. -> CLT_WEB_BODY* (the values, separated by
                            * CLAUDE_WEB_JSON_SEP), CLT_RESULT */
  CLT_WEB_IMAGE    = 0x55, /* payload: none. Decode the held reply (PNG or
                            * JPEG). -> CLT_WEB_HEAD with the size in w, h, then
                            * CLT_RESULT; view it with CLT_GAL_VIEW and id
                            * CLAUDE_XKCD_VIEW_ID */
  CLT_WEB_HEAD     = 0x56, /* response: ClaudeLinkWebHead */
  CLT_WEB_BODY     = 0x57, /* response: uint32_t offset + bytes */
  CLT_WEB_NEED     = 0x58, /* response: uint32_t offset to send again from */

  /* --- Firmware update over Wi-Fi (CLF_OTA) --- */
  CLT_OTA_CHECK    = 0x59, /* payload: URL of an update manifest (ota.json).
                            * -> CLT_OTA_INFO or CLT_ERR */
  CLT_OTA_INFO     = 0x5A, /* response: ClaudeLinkOtaInfo */
  CLT_OTA_START    = 0x5B, /* payload: none; install what CHECK found.
                            * -> CLT_OTA_INFO (progress)*, CLT_RESULT, then the
                            * bridge restarts; or CLT_ERR */

  /* --- Tuning without a new firmware (CLF_SPEED, CLF_CONFIG) --- */
  CLT_LINK_SPEED   = 0x5C, /* payload: ClaudeLinkSpeed. -> CLT_RESULT at the old
                            * speed, then the bridge switches */
  CLT_CFG_SET      = 0x5D, /* payload: ClaudeLinkCfg; kept in flash.
                            * -> CLT_RESULT or CLT_ERR */
  CLT_CFG_GET      = 0x5E, /* payload: ClaudeLinkCfg (key only). -> CLT_CFG_SET */
  CLT_SLEEP_SOON   = 0x5F, /* payload: uint16_t seconds: the app is closing, so
                            * sleep after that long without another frame */

  /* --- Upkeep without a cable (CLF_RESTART) --- */
  CLT_RESTART      = 0x60, /* payload: uint8_t CLR_*. -> CLT_RESULT, then the
                            * bridge restarts; or CLT_ERR */
  CLT_FILE_READ    = 0x61, /* payload: ClaudeLinkFileRead: the original JPEG of
                            * a saved photo. -> CLT_WEB_BODY*, CLT_RESULT with
                            * the photo's full size */

  /* --- Networks and certificates (CLF_SETUP) --- */
  CLT_CERT_PUT     = 0x62, /* payload: ClaudeLinkCertPut + bytes of a PEM or DER
                            * file, in order. -> CLT_RESULT for each piece (the
                            * last one's bytes = certificates kept) or CLT_ERR */
  CLT_CERT_LIST    = 0x63, /* -> CLT_WEB_BODY* (lines: name, tab, valid until),
                            * CLT_RESULT with their number */
  CLT_CERT_DELETE  = 0x64, /* payload: uint8_t index, 0xFF = all.
                            * -> CLT_RESULT or CLT_ERR */
  CLT_WIFI_SAVE    = 0x65, /* payload: ClaudeLinkWifiConnect: keep this network
                            * even if it is out of reach now, and try it first.
                            * -> CLT_RESULT at once; ask CLT_WIFI_STATUS */
  CLT_WIFI_SAVED   = 0x66, /* -> CLT_WEB_BODY* (saved names, one a line, the first
                            * tried first), CLT_RESULT with their number.
                            * CLT_WIFI_FORGET with a name as its payload then
                            * forgets that one: -> CLT_RESULT or CLT_ERR */

  /* --- Live camera (CLF_LIVE) --- */
  CLT_CAM_LIVE     = 0x67, /* payload: ClaudeLinkCamLive: one small picture of
                            * what the camera sees now. -> CLT_GAL_IMG_INFO,
                            * CLT_GAL_IMG_DATA*, CLT_RESULT, or CLT_ERR. The
                            * camera stays on for the next one, until any other
                            * request or CLAUDE_LIVE_IDLE_MS without one */
} ClaudeLinkType;

/* Error codes carried in ClaudeLinkErr.code. */
typedef enum {
  CLE_NONE          = 0,
  CLE_BAD_REQUEST   = 1,
  CLE_WIFI_DOWN     = 2,  /* not associated / no IP */
  CLE_WIFI_AUTH     = 3,  /* wrong PSK */
  CLE_DNS           = 4,
  CLE_TLS           = 5,  /* handshake / cert failure */
  CLE_HTTP          = 6,  /* non-2xx from api.anthropic.com; status in detail */
  CLE_NO_API_KEY    = 7,
  CLE_TIMEOUT       = 8,
  CLE_OOM           = 9,
  CLE_CANCELLED     = 10,
  CLE_INTERNAL      = 11,
  CLE_CAMERA        = 12, /* no camera / capture or SPI failure / no held image */
} ClaudeLinkError;

/* Wi-Fi association state for CLT_WIFI_STATE. */
typedef enum {
  CLW_IDLE        = 0,
  CLW_CONNECTING  = 1,
  CLW_CONNECTED   = 2,  /* has IP */
  CLW_FAILED      = 3,
} ClaudeLinkWifiPhase;

/* All payload structs are packed and little-endian. Both sides are little-endian
 * ARM/Cortex-M, so no byte-swapping is required; the attribute only removes
 * padding so the layout is identical across compilers. */
#if defined(__GNUC__)
#  define CLT_PACKED __attribute__((packed))
#else
#  define CLT_PACKED
#endif

typedef struct CLT_PACKED {
  uint8_t  version;       /* CLAUDE_LINK_VERSION */
  uint8_t  role;          /* 0 = calculator, 1 = Pico */
  uint16_t max_payload;   /* sender's CLAUDE_LINK_MAX_PAYLOAD */
} ClaudeLinkHello;

/* What newer bridges answer HELLO with: the same four bytes, then what they
 * can do. Older apps read only the first four. */
typedef struct CLT_PACKED {
  ClaudeLinkHello base;
  uint32_t features;      /* CLF_* */
  uint32_t build;         /* firmware build number (esp32/build_number.txt) */
  char     variant[16];   /* "s3-1wire" or "s3-2wire" */
} ClaudeLinkHelloExt;

#define CLF_WEB     (1u << 0)
#define CLF_OTA     (1u << 1)
#define CLF_SPEED   (1u << 2)
#define CLF_CONFIG  (1u << 3)
#define CLF_SLEEP   (1u << 4)
#define CLF_RESTART (1u << 5)    /* CLT_RESTART and CLT_FILE_READ */

#define CLF_SETUP   (1u << 6)    /* CLT_CERT_*, CLT_WIFI_SAVE; several networks */
#define CLF_LIVE    (1u << 7)    /* CLT_CAM_LIVE, ClaudeLinkCamReq.flags */

typedef struct CLT_PACKED {
  uint16_t offset;
  uint16_t total;                /* size of the whole file, at most 20000 */
} ClaudeLinkCertPut;

/* CLT_RESTART: what to start. */
#define CLR_AGAIN    0u          /* the same firmware */
#define CLR_PREVIOUS 1u          /* the one before the last update, on trial */
#define CLR_DOWNLOAD 2u          /* the chip's USB download mode, for esptool;
                                  * only with a computer on the USB port */

typedef struct CLT_PACKED {
  uint32_t id;                   /* photo id; 0 = the photo held for Claude */
  uint32_t offset;
  uint32_t len;                  /* 0 = to the end */
} ClaudeLinkFileRead;

typedef struct CLT_PACKED {
  char     ssid[33];      /* NUL-terminated */
  char     psk[64];       /* NUL-terminated; empty => open network */
} ClaudeLinkWifiConnect;

typedef struct CLT_PACKED {
  char     ssid[33];      /* NUL-terminated */
  int8_t   rssi;          /* dBm */
  uint8_t  auth;          /* 0 = open, 1 = secured */
  uint8_t  channel;
} ClaudeLinkWifiAp;

typedef struct CLT_PACKED {
  uint8_t  phase;         /* ClaudeLinkWifiPhase */
  uint8_t  reserved;
  char     ssid[33];      /* currently associated SSID, or "" */
  uint8_t  ip[4];         /* 0.0.0.0 until CLW_CONNECTED */
} ClaudeLinkWifiState;

/* CLT_API_REQUEST payload = this header immediately followed by `prompt_len`
 * bytes of UTF-8 prompt text (not NUL-terminated). The Pico builds the JSON
 * body for POST https://api.anthropic.com/v1/messages itself, so model and
 * limits travel as fields rather than raw JSON. */
typedef struct CLT_PACKED {
  uint16_t prompt_len;    /* bytes of prompt following this header */
  uint16_t max_tokens;    /* clamped by the Pico to a sane ceiling */
  char     model[48];     /* NUL-terminated model id, e.g. claude-sonnet-5-5 */
  uint8_t  stream;        /* 1 => reply delivered as CLT_STREAM chunks */
  uint8_t  attach_image;  /* 1 => attach the JPEG held by the last CLT_CAM_CAPTURE
                           * (was reserved[0]; old senders zero it) */
  uint8_t  mode;          /* ClaudeLinkMode: picks the system prompt
                           * (was reserved[0]; old senders zero it) */
  uint8_t  reserved;
} ClaudeLinkApiRequest;

/* ClaudeLinkApiRequest.mode. The bridge turns it into the request's system
 * prompt (shared/claude_prompts.h). */
typedef enum {
  CLM_NONE       = 0,   /* no system prompt (older calculator apps) */
  CLM_CHAT       = 1,   /* short plain-text answers */
  CLM_SOLVE      = 2,   /* full worked solution */
  CLM_NEXT_STEP  = 3,   /* only the next step of the user's working */
  CLM_CALCULATOR = 4,   /* solution + "C"/"G" lines for Calculation/Grapher */
  CLM_CAS        = 5,   /* online CAS: Claude runs Python (SymPy...) with the
                         * API's code execution tool; same C/G/E lines */
} ClaudeLinkMode;

/* attach_image reused a reserved byte: the header must stay 56 bytes so v1 and
 * v2 builds agree on where the prompt starts. */
_Static_assert(sizeof(ClaudeLinkApiRequest) == 56, "ClaudeLinkApiRequest layout changed");

typedef struct CLT_PACKED {
  uint32_t total_text_bytes; /* total CLT_STREAM bytes sent before this */
  uint16_t http_status;      /* 200 on success */
  uint16_t reserved;
} ClaudeLinkResult;

typedef struct CLT_PACKED {
  uint8_t  code;          /* ClaudeLinkError */
  uint8_t  reserved;
  uint16_t detail;        /* e.g. HTTP status for CLE_HTTP */
  char     msg[96];       /* NUL-terminated human-readable, best effort */
} ClaudeLinkErr;

/* ---- Camera ----
 * The protocol structs are always compiled (both sides, camera build or not);
 * only the code paths that act on them are gated by CAMERA / WITH_CAMERA. */

/* Preview pixel formats (ClaudeLinkCamPreview.format). Multi-byte pixels are
 * little-endian on the wire. */
typedef enum {
  CLAUDE_CAM_FMT_RGB565 = 0,  /* 2 bytes/pixel */
  CLAUDE_CAM_FMT_RGB332 = 1,  /* 1 byte/pixel: RRRGGGBB */
  CLAUDE_CAM_FMT_GRAY8  = 2,  /* 1 byte/pixel: luma */
} ClaudeCamFormat;

static inline uint8_t claude_cam_fmt_bpp(uint8_t fmt) {
  return fmt == CLAUDE_CAM_FMT_RGB565 ? 2u : 1u;
}

/* Decode one wire preview pixel (at p) to native RGB565 for the display. */
static inline uint16_t claude_cam_px_to_rgb565(uint8_t fmt, const uint8_t *p) {
  if (fmt == CLAUDE_CAM_FMT_RGB565) return (uint16_t)(p[0] | (p[1] << 8));
  uint8_t v = p[0];
  if (fmt == CLAUDE_CAM_FMT_GRAY8) {
    return (uint16_t)(((v >> 3) << 11) | ((v >> 2) << 5) | (v >> 3));
  }
  /* RGB332: widen each field by repeating its top bits */
  uint8_t r3 = (uint8_t)(v >> 5), g3 = (uint8_t)((v >> 2) & 7u), b2 = (uint8_t)(v & 3u);
  uint16_t r5 = (uint16_t)((r3 << 2) | (r3 >> 1));
  uint16_t g6 = (uint16_t)((g3 << 3) | g3);
  uint16_t b5 = (uint16_t)((b2 << 3) | (b2 << 1) | (b2 >> 1));
  return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

typedef struct CLT_PACKED {
  uint8_t  want_autofocus;   /* 1 => single-shot AF before capture (no-op on fixed focus) */
  uint8_t  flags;            /* CLC_* (CLF_LIVE; older bridges ignore it) */
  uint8_t  reserved[2];
} ClaudeLinkCamReq;

/* Only save the photo for the Photos app: no preview, nothing held for Claude.
 * CLT_RESULT comes once it is saved, with its id in total_text_bytes. */
#define CLC_SAVE_ONLY 1u

typedef struct CLT_PACKED {
  uint16_t out_w, out_h;     /* at most 320x240; 0 = switch the camera off,
                              * answered by CLT_RESULT alone */
  uint8_t  quality;          /* JPEG quality 1-100, 0 = bridge default */
  uint8_t  reserved[3];
} ClaudeLinkCamLive;

#define CLAUDE_LIVE_IDLE_MS 4000u

typedef struct CLT_PACKED {
  uint16_t width;            /* preview width  (e.g. 160) */
  uint16_t height;           /* preview height (e.g. 120) */
  uint8_t  format;           /* ClaudeCamFormat */
  uint8_t  reserved;
  uint32_t total_bytes;      /* width * height * bpp */
  /* informational: the JPEG held for the next request */
  uint32_t jpeg_bytes;
  uint16_t jpeg_width;
  uint16_t jpeg_height;
} ClaudeLinkCamPreview;

/* Each CLT_CAM_PREVIEW_DATA carries its byte offset into the preview, so a
 * frame dropped on a CRC error leaves a gap instead of shifting every later
 * row. Chunks are a multiple of 4 bytes, so no pixel straddles two frames. */
typedef struct CLT_PACKED {
  uint32_t offset;
} ClaudeLinkCamPreviewData;

#define CLAUDE_CAM_PREVIEW_CHUNK \
  ((CLAUDE_LINK_MAX_PAYLOAD - (unsigned)sizeof(ClaudeLinkCamPreviewData)) & ~3u)

/* ---- Photo gallery ----
 * Each photo has an id (increasing; newer photos have larger ids). The bridge
 * renders any rectangle of a photo, scaled to out_w x out_h, as a baseline
 * JPEG, which the calculator decodes itself: a 320x240 screen is about 15 KB,
 * under 2 s on the link, where raw pixels would take 13 s. */
typedef struct CLT_PACKED {
  uint16_t first;            /* index into the newest-first list */
  uint16_t max;              /* most ids wanted (capped to fit one frame) */
} ClaudeLinkGalListReq;

typedef struct CLT_PACKED {
  uint16_t count;            /* photos stored */
  uint16_t first;            /* index of ids[0] in the newest-first list */
  uint16_t n;                /* ids that follow this header */
  uint16_t reserved;
  uint32_t free_kb;          /* space left before the oldest photos get reused */
  uint32_t total_kb;
} ClaudeLinkGalInfo;

#define CLAUDE_GAL_MAX_IDS \
  ((CLAUDE_LINK_MAX_PAYLOAD - (unsigned)sizeof(ClaudeLinkGalInfo)) / 4u)

typedef struct CLT_PACKED {
  uint32_t id;
  uint16_t src_x, src_y;     /* rectangle of the photo, in its own pixels; */
  uint16_t src_w, src_h;     /* src_w == 0 means the whole photo */
  uint16_t out_w, out_h;     /* size of the JPEG to send (at most 320x240) */
  uint8_t  quality;          /* JPEG quality 1-100, 0 = bridge default */
  uint8_t  reserved[3];
  uint32_t resume_offset;    /* resend from this byte of the same render */
} ClaudeLinkGalView;

typedef struct CLT_PACKED {
  uint32_t id;
  uint16_t photo_w, photo_h; /* the stored photo */
  uint16_t out_w, out_h;     /* the JPEG that follows */
  uint32_t jpeg_bytes;
  uint16_t index;            /* position in the newest-first list */
  uint16_t count;            /* photos stored */
} ClaudeLinkGalImg;

/* ---- xkcd ---- */
/* CLT_GAL_VIEW id that shows the comic the last CLT_XKCD_GET loaded. */
#define CLAUDE_XKCD_VIEW_ID 0xFFFFFFFEu

typedef struct CLT_PACKED {
  uint32_t num;              /* this comic */
  uint32_t latest;           /* the newest comic's number */
  uint16_t w, h;             /* the image as the bridge holds it (shrunk if huge) */
  uint16_t year;
  uint8_t  month, day;
  char     title[64];        /* NUL-terminated, UTF-8 */
  uint16_t alt_len;          /* bytes of alt text after this struct */
  uint16_t reserved;
} ClaudeLinkXkcdInfo;

/* ---- Web requests ----
 * The calculator uploads one block, url_len + headers_len + body_len bytes:
 *   the URL            https://... (or http://...)
 *   the headers        "Name: value\n" lines
 *   the body           sent as it is
 * in CLT_WEB_PUT frames, in order, then sends CLT_WEB_SEND. Frames lost on the
 * way are asked for again with CLT_WEB_NEED.
 *
 * The API key never leaves the bridge: with CLW_F_API_KEY it adds the stored
 * key as x-api-key, and only for https://api.anthropic.com/. With CLW_F_PHOTO
 * the single byte CLAUDE_WEB_PHOTO_MARK in the body (never valid in JSON) is
 * replaced by the held photo in base64.
 *
 * While the bridge waits for the server it sends CLT_PONG about every 5 s, so
 * the calculator can tell waiting from a dead link. CLT_API_CANCEL stops it. */
typedef enum {
  CLW_SINK_STREAM = 0,    /* CLT_WEB_HEAD, then the reply as CLT_WEB_BODY */
  CLW_SINK_HOLD   = 1,    /* keep the reply on the bridge; CLT_WEB_HEAD at the
                           * end, then use WEB_READ, WEB_JSON or WEB_IMAGE */
  CLW_SINK_CLAUDE = 2,    /* a streamed Messages API reply: only its text, as
                           * CLT_STREAM. RESULT.reserved has CLW_STOP_*. When
                           * the API refuses, CLT_ERR carries its message. */
} ClaudeLinkWebSink;

#define CLW_F_API_KEY     (1u << 0)
#define CLW_F_PHOTO       (1u << 1)
#define CLW_F_KEEP_PHOTO  (1u << 2)  /* don't drop the photo after a success */
#define CLW_F_NO_REDIRECT (1u << 3)

#define CLW_STOP_PAUSED    (1u << 0) /* server tools hit their limit of rounds */
#define CLW_STOP_TRUNCATED (1u << 1) /* max_tokens */
#define CLW_STOP_REFUSED   (1u << 2)

#define CLAUDE_WEB_PHOTO_MARK 0x01u
#define CLAUDE_WEB_JSON_SEP   0x1Fu
#define CLAUDE_WEB_REQ_MAX    (256u * 1024u)
#define CLAUDE_WEB_CHUNK      ((CLAUDE_LINK_MAX_PAYLOAD - 4u) & ~3u)

typedef struct CLT_PACKED {
  char     method[8];        /* "GET", "POST", ... NUL-terminated */
  uint8_t  sink;             /* ClaudeLinkWebSink */
  uint8_t  flags;            /* CLW_F_* */
  uint16_t timeout_s;        /* longest silence from the server; 0 = 60 */
  uint16_t url_len;
  uint16_t headers_len;
  uint32_t body_len;
  uint32_t max_reply;        /* most reply bytes to take; 0 = 1 MB */
} ClaudeLinkWebOpen;

typedef struct CLT_PACKED {
  uint32_t offset;
  uint32_t len;              /* 0 = to the end */
} ClaudeLinkWebRead;

typedef struct CLT_PACKED {
  uint16_t status;           /* HTTP status */
  uint16_t w, h;             /* after CLT_WEB_IMAGE, else 0 */
  uint16_t reserved;
  uint32_t body_len;         /* HOLD: bytes held. STREAM: Content-Length or
                              * 0xFFFFFFFF if the server did not say */
  char     type[64];         /* Content-Type, NUL-terminated */
} ClaudeLinkWebHead;

/* ---- Updates ---- */
typedef struct CLT_PACKED {
  uint32_t running;          /* build number now running */
  uint32_t available;        /* build number the manifest offers */
  uint32_t size;             /* its size in bytes */
  uint32_t done;             /* bytes installed so far (during CLT_OTA_START) */
} ClaudeLinkOtaInfo;

/* ---- Link speed ----
 * Both ends start at 115200 baud and go back to it on their own: the bridge
 * when no valid frame arrives within a second of the switch, or for 3 s after
 * that while it is idle. pace_ms is the gap after each frame of a picture or
 * reply (0xFFFF = leave it). */
#define CLAUDE_LINK_BASE_BAUD 115200u
typedef struct CLT_PACKED {
  uint32_t baud;
  uint16_t pace_ms;
  uint16_t reserved;
} ClaudeLinkSpeed;

/* ---- Settings kept on the bridge ----
 * idle_s, photo_idle_s   seconds before deep sleep (normally / photo waiting)
 * pace_ms                gap after each picture frame at 115200 baud
 * cam_mirror, cam_flip   0/1
 * setup_id               which stamp-setup.txt was applied last (its checksum)
 * vbat_mv, on_battery, collisions   readings, only for CFG_GET
 * cam_full               1: 2048x1536 photos, 0: 1600x1200 (more of them fit)
 * cam_quality            JPEG quality, lower is better (4-40)
 * cam_level              exposure target, -5 (dark) to 5 (bright)
 * cam_night              1: let frames get longer in the dark (more blur)
 * cam_settle             frames thrown away first while the exposure settles
 * preview_be             0/1: byte order of the camera preview
 * An unset key reads as its built-in default. */
typedef struct CLT_PACKED {
  char     key[15];          /* NUL-terminated */
  uint8_t  is_default;       /* in the answer to CFG_GET */
  int32_t  value;
} ClaudeLinkCfg;

/* ---- CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection) ---- */
static inline uint16_t claude_link_crc16(const uint8_t *data, size_t len) {
  uint16_t crc = 0xFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for (int b = 0; b < 8; b++) {
      crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                            : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

#endif /* CLAUDE_LINK_H */
