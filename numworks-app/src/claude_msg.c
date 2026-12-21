/* claude_msg.c — writes the Messages API request (platform.claude.com/docs).
 *
 * Everything about the request is decided here, so new models and options need
 * only this app rebuilt. The bridge adds the API key and, in place of the byte
 * CLAUDE_WEB_PHOTO_MARK, the photo. */
#include "claude_msg.h"
#include "claude_prompts.h"

#include <stdio.h>
#include <string.h>

#define API_URL "https://api.anthropic.com/v1/messages"

/* These models always think before they answer, and that counts here. */
#define MAX_TOKENS 16000

typedef struct { char *s; size_t n, cap; } out;

static void put(out *o, const char *s, size_t n) {
  if (o->n + n < o->cap) memcpy(o->s + o->n, s, n);
  o->n += n;                           /* past cap: too long, checked once */
}
static void puts_(out *o, const char *s) { put(o, s, strlen(s)); }

/* A JSON string; UTF-8 passes through. */
static void put_json(out *o, const char *s, size_t n) {
  put(o, "\"", 1);
  for (size_t i = 0; i < n; i++) {
    const unsigned char c = (unsigned char)s[i];
    char u[8];
    if (c == '"' || c == '\\') { put(o, "\\", 1); put(o, s + i, 1); }
    else if (c == '\n') put(o, "\\n", 2);
    else if (c < 0x20) { snprintf(u, sizeof(u), "\\u%04x", c); put(o, u, 6); }
    else put(o, s + i, 1);
  }
  put(o, "\"", 1);
}

static bool is(const char *model, const char *prefix) {
  return strncmp(model, prefix, strlen(prefix)) == 0;
}

/* Models for which Anthropic retries a request its safety filter declines on
 * another model ("fallbacks"). */
static bool has_fallbacks(const char *m) {
  return is(m, "claude-fable-5") || is(m, "claude-opus-5") ||
         is(m, "claude-sonnet-5-5") || is(m, "claude-sonnet-5-6");
}

/* extras: the options a model or account might refuse. */
static size_t write_body(char *buf, size_t cap, const char *model, uint8_t mode,
                         const char *prompt, size_t prompt_len, bool photo, bool extras) {
  out o = { buf, 0, cap };
  const char *system = claude_system_prompt(mode);
  char t[64];
  puts_(&o, "{\"model\":");
  put_json(&o, model, strlen(model));
  snprintf(t, sizeof(t), ",\"max_tokens\":%d,\"stream\":true", MAX_TOKENS);
  puts_(&o, t);
  if (extras) {
    puts_(&o, ",\"output_config\":{\"effort\":\"");
    puts_(&o, mode == CLM_CAS ? "high" : mode == CLM_CHAT ? "low" : "medium");
    puts_(&o, "\"}");
    if (has_fallbacks(model)) puts_(&o, ",\"fallbacks\":\"default\"");
  }
  if (system) {
    puts_(&o, ",\"system\":");
    put_json(&o, system, strlen(system));
  }
  if (mode == CLM_CAS)
    puts_(&o, ",\"tools\":[{\"type\":\"code_execution_20260521\",\"name\":\"code_execution\"}]");
  puts_(&o, ",\"messages\":[{\"role\":\"user\",\"content\":[");
  if (photo) {
    puts_(&o, "{\"type\":\"image\",\"source\":{\"type\":\"base64\","
              "\"media_type\":\"image/jpeg\",\"data\":\"");
    const char mark = CLAUDE_WEB_PHOTO_MARK;
    put(&o, &mark, 1);
    puts_(&o, "\"}},");
  }
  puts_(&o, "{\"type\":\"text\",\"text\":");
  put_json(&o, prompt, prompt_len);
  puts_(&o, "}]}]}");
  return o.n < cap ? o.n : 0;
}

/* So that a retry never repeats text already shown. */
typedef struct { net_data_fn fn; void *ctx; bool any; } relay;
static void relay_text(const char *p, size_t n, void *cx) {
  relay *y = cx;
  y->any = true;
  y->fn(p, n, y->ctx);
}

bool claude_ask(const char *model, uint8_t mode, const char *prompt, size_t prompt_len,
                bool photo, net_data_fn fn, void *ctx, net_reply *r) {
  static char body[10240];
  relay y = { fn, ctx, false };
  for (int plain = 0; plain < 2; plain++) {
    net_request q = {
      .url = API_URL,
      .headers = !plain && has_fallbacks(model)
                     ? "content-type: application/json\nanthropic-version: 2023-06-01\n"
                       "anthropic-beta: server-side-fallback-2026-07-01\n"
                     : "content-type: application/json\nanthropic-version: 2023-06-01\n",
      .body = body,
      .body_len = (uint32_t)write_body(body, sizeof(body), model, mode, prompt, prompt_len, photo, !plain),
      .sink = CLW_SINK_CLAUDE,
      .flags = (uint8_t)(CLW_F_API_KEY | (photo ? CLW_F_PHOTO : 0u)),
      .timeout_s = 200,                /* thinking, or Python running */
    };
    if (q.body_len == 0) {
      memset(r, 0, sizeof(*r));
      r->err = CLE_BAD_REQUEST;
      snprintf(r->errmsg, sizeof(r->errmsg), "the question is too long");
      return false;
    }
    if (net_send(&q, relay_text, &y, r)) return true;
    /* 400 before any text: once more without the optional extras. */
    if (r->status != 400 || y.any) return false;
  }
  return false;
}

const char *claude_stop_note(uint16_t stop) {
  if (stop & CLW_STOP_REFUSED)   return "\n[Claude declined this request.]";
  if (stop & CLW_STOP_TRUNCATED) return "\n[Cut off: the answer got too long.]";
  if (stop & CLW_STOP_PAUSED)
    return "\n[Stopped early: Python needed too many rounds. Ask for a smaller part.]";
  return NULL;
}
