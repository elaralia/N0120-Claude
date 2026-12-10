/* n0120_handoff.h — results an external app hands to the Calculation and
 * Grapher apps of the N0120 custom Epsilon (epsilon-patches/).
 *
 * The app keeps one N0120HandoffBlock in a static (zero-initialised) buffer.
 * When it exits, by returning or by the Home key, the patched userland scans
 * the external apps' RAM for magic0/magic1, checks the hash and copies the
 * text out before that RAM is reused:
 *   - "G <function>" lines are added to Grapher straight away,
 *   - "C <expression>" lines are pushed to the Calculation history the next
 *     time Calculation opens,
 *   - "E <equation>" lines replace the Equations app's list the next time
 *     it opens (they are solved together, as one system),
 *   - "Q <question>" and "T <text>" lines (the question and Claude's answer)
 *     become the "Claude" page of Notes (Shift then Ans); a Q line starts a
 *     new page.
 * Lines are '\n'-separated, in Epsilon's text syntax (e.g. "C 2*sin(30)",
 * "G y=x^2-3"). A stock Epsilon ignores the block.
 *
 * A copy of this file is in the Epsilon patch as
 * epsilon/apps/n0120_handoff_format.h: keep the two identical. */
#ifndef N0120_HANDOFF_H
#define N0120_HANDOFF_H

#include <stdint.h>

#define N0120_HANDOFF_MAGIC0   0x4E314843u /* "CH1N" */
#define N0120_HANDOFF_MAGIC1   0xB1CEB7BCu /* ~MAGIC0 */
#define N0120_HANDOFF_TEXT_MAX 4096u

typedef struct {
  uint32_t magic0;
  uint32_t magic1;
  uint32_t len;   /* bytes of text used, <= N0120_HANDOFF_TEXT_MAX */
  uint32_t hash;  /* n0120_handoff_hash(text, len) */
  char     text[N0120_HANDOFF_TEXT_MAX];
} N0120HandoffBlock;

/* FNV-1a, 32 bit. */
static inline uint32_t n0120_handoff_hash(const char *s, uint32_t n) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < n; i++) {
    h ^= (uint8_t)s[i];
    h *= 16777619u;
  }
  return h;
}

#endif /* N0120_HANDOFF_H */
