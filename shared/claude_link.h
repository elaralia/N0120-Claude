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
  uint8_t  reserved[3];
} ClaudeLinkCamReq;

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
