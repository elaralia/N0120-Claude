/* claude_msg.h — a Claude API request, written on the calculator. */
#ifndef NWAPP_CLAUDE_MSG_H
#define NWAPP_CLAUDE_MSG_H

#include "net.h"

/* Ask `model` in a ClaudeLinkMode; the reply's text goes to fn as it comes.
 * photo: with the photo the bridge holds. */
bool claude_ask(const char *model, uint8_t mode, const char *prompt, size_t prompt_len,
                bool photo, net_data_fn fn, void *ctx, net_reply *r);

/* Why a reply ended early, to show under it; NULL if it did not. */
const char *claude_stop_note(uint16_t stop);

#endif
