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
#define CLAUDE_LINK_VERSION        1u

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

  /* --- Responses (Pico -> calculator) --- */
  CLT_WIFI_AP      = 0x30, /* streamed: ClaudeLinkWifiAp, one per network */
  CLT_WIFI_STATE   = 0x31, /* payload: ClaudeLinkWifiState */
  CLT_STREAM       = 0x40, /* payload: raw UTF-8 text chunk of the reply */
  CLT_RESULT       = 0x41, /* payload: ClaudeLinkResult, terminal success */
  CLT_ERR          = 0x42, /* payload: ClaudeLinkErr, terminal failure */
  CLT_LOG          = 0x43, /* payload: UTF-8 debug text, advisory only */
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
  char     model[48];     /* NUL-terminated model id, e.g. claude-opus-4-8 */
  uint8_t  stream;        /* 1 => reply delivered as CLT_STREAM chunks */
  uint8_t  reserved[3];
} ClaudeLinkApiRequest;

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
