/* claude_link_frame.h — Header-only frame encoder and streaming decoder for the
 * claude_link protocol. Shared verbatim by both sides.
 *
 * No dynamic allocation, no libc beyond memcpy. The decoder is a byte-at-a-time
 * state machine so it works equally on the Pico's buffered UART and on the
 * calculator, where we read one byte at a time out of the USART data register.
 */

#ifndef CLAUDE_LINK_FRAME_H
#define CLAUDE_LINK_FRAME_H

#include "claude_link.h"
#include <string.h>

/* ---- Encoder ---------------------------------------------------------- */

/* Serialise one frame into `out` (which must hold CLAUDE_LINK_MAX_FRAME bytes).
 * Returns the number of bytes written, or 0 if payload is too long. */
static inline size_t claude_frame_encode(uint8_t type,
                                         const void *payload, size_t len,
                                         uint8_t *out) {
  if (len > CLAUDE_LINK_MAX_PAYLOAD) return 0;
  size_t n = 0;
  out[n++] = CLAUDE_LINK_SOF;
  out[n++] = type;
  out[n++] = (uint8_t)(len & 0xFFu);
  out[n++] = (uint8_t)((len >> 8) & 0xFFu);
  if (len && payload) {
    memcpy(out + n, payload, len);
    n += len;
  }
  /* CRC covers everything after SOF: type, len, payload. */
  uint16_t crc = claude_link_crc16(out + 1, 3 + len);
  out[n++] = (uint8_t)(crc & 0xFFu);
  out[n++] = (uint8_t)((crc >> 8) & 0xFFu);
  return n;
}

/* ---- Decoder ---------------------------------------------------------- */

typedef enum {
  CFS_SOF = 0,
  CFS_TYPE,
  CFS_LEN_LO,
  CFS_LEN_HI,
  CFS_PAYLOAD,
  CFS_CRC_LO,
  CFS_CRC_HI,
} ClaudeFrameStage;

typedef struct {
  ClaudeFrameStage stage;
  uint8_t  type;
  uint16_t len;
  uint16_t idx;
  uint16_t crc_rx;
  uint8_t  payload[CLAUDE_LINK_MAX_PAYLOAD];
} ClaudeFrameDecoder;

static inline void claude_frame_reset(ClaudeFrameDecoder *d) {
  d->stage = CFS_SOF;
  d->idx = 0;
}

/* Feed one byte. Returns 1 and fills out_type/out_len when a CRC-valid frame
 * completes (payload is in d->payload); returns 0 otherwise. On any structural
 * or CRC error the decoder silently resynchronises. */
static inline int claude_frame_feed(ClaudeFrameDecoder *d, uint8_t byte,
                                    uint8_t *out_type, uint16_t *out_len) {
  switch (d->stage) {
    case CFS_SOF:
      if (byte == CLAUDE_LINK_SOF) d->stage = CFS_TYPE;
      return 0;
    case CFS_TYPE:
      d->type = byte;
      d->stage = CFS_LEN_LO;
      return 0;
    case CFS_LEN_LO:
      d->len = byte;
      d->stage = CFS_LEN_HI;
      return 0;
    case CFS_LEN_HI:
      d->len |= (uint16_t)byte << 8;
      if (d->len > CLAUDE_LINK_MAX_PAYLOAD) {   /* bogus length: resync */
        claude_frame_reset(d);
        /* The offending byte might itself be a real SOF. */
        if (byte == CLAUDE_LINK_SOF) d->stage = CFS_TYPE;
        return 0;
      }
      d->idx = 0;
      d->stage = (d->len == 0) ? CFS_CRC_LO : CFS_PAYLOAD;
      return 0;
    case CFS_PAYLOAD:
      d->payload[d->idx++] = byte;
      if (d->idx >= d->len) d->stage = CFS_CRC_LO;
      return 0;
    case CFS_CRC_LO:
      d->crc_rx = byte;
      d->stage = CFS_CRC_HI;
      return 0;
    case CFS_CRC_HI: {
      d->crc_rx |= (uint16_t)byte << 8;
      /* Recompute over type, len_lo, len_hi, payload. */
      uint8_t hdr[3] = { d->type, (uint8_t)(d->len & 0xFF),
                         (uint8_t)(d->len >> 8) };
      uint16_t crc = claude_link_crc16(hdr, 3);
      /* continue CRC over payload without copying: fold payload in */
      {
        uint16_t c = crc;
        for (uint16_t i = 0; i < d->len; i++) {
          c ^= (uint16_t)d->payload[i] << 8;
          for (int b = 0; b < 8; b++)
            c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x1021u)
                              : (uint16_t)(c << 1);
        }
        crc = c;
      }
      claude_frame_reset(d);
      if (crc == d->crc_rx) {
        *out_type = d->type;
        *out_len = d->len;
        return 1;
      }
      return 0;
    }
  }
  claude_frame_reset(d);
  return 0;
}

#endif /* CLAUDE_LINK_FRAME_H */
