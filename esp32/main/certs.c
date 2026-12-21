/* certs.c — certificates the user trusts besides the built-in list, such as
 * the one a school network wants installed (CLT_CERT_*, claude_link.h).
 *
 * Kept in flash as DER, one blob each. certs_attach() is used for every https
 * connection except firmware updates (ota.c, built-in list only): a server
 * passes if its chain ends in a built-in root or in one of these. Whoever holds the key of an added certificate can read everything
 * the bridge sends through their network, the API key included. */
#include "certs.h"
#include "ext.h"

#include <stdio.h>
#include <string.h>

#include "claude_link.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "../../pico/src/bridge.h"
#include "../../pico/src/link.h"

#define NS         "certs"
#define MAX_CERTS  8
#define MAX_DER    3000u
#define MAX_TOTAL  9000u               /* the settings share 20 KB of flash */
#define MAX_UPLOAD 20000u

static mbedtls_x509_crt g_chain;
static bool     g_ready;
static unsigned g_count;

static void key_of(unsigned i, char out[4]) { snprintf(out, 4, "c%u", i % 10u); }

/* Read the saved certificates into g_chain. */
static void load(void) {
  if (g_ready) mbedtls_x509_crt_free(&g_chain);
  mbedtls_x509_crt_init(&g_chain);
  g_ready = true;
  g_count = 0;
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
  uint8_t *der = heap_caps_malloc(MAX_DER, MALLOC_CAP_SPIRAM);
  for (unsigned i = 0; der && i < MAX_CERTS; i++) {
    char k[4];
    size_t n = MAX_DER;
    key_of(i, k);
    if (nvs_get_blob(h, k, der, &n) != ESP_OK) break;
    if (mbedtls_x509_crt_parse_der(&g_chain, der, n) == 0) g_count++;
  }
  heap_caps_free(der);
  nvs_close(h);
}

/* Write the certificates of `list` except number `skip`. false: no room. */
static bool save(const mbedtls_x509_crt *list, int skip) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
  bool ok = nvs_erase_all(h) == ESP_OK;
  unsigned n = 0;
  int i = 0;
  for (const mbedtls_x509_crt *c = list; ok && c && c->raw.len; c = c->next, i++) {
    char k[4];
    if (i == skip) continue;
    key_of(n++, k);
    ok = nvs_set_blob(h, k, c->raw.p, c->raw.len) == ESP_OK;
  }
  ok = nvs_commit(h) == ESP_OK && ok;
  nvs_close(h);
  return ok;
}

esp_err_t certs_attach(void *conf) {
  esp_err_t e = esp_crt_bundle_attach(conf);
  if (!g_ready) load();
  /* The bundle works through its verify callback, which only steps in where
   * this list has not already vouched for the server. */
  if (e == ESP_OK && g_count) mbedtls_ssl_conf_ca_chain(conf, &g_chain, NULL);
  return e;
}

/* ---- messages ---- */

static uint8_t *g_up;
static uint32_t g_up_len, g_up_next;

/* NULL, or why not. */
static const char *add(uint8_t *buf, size_t n) {
  mbedtls_x509_crt in;
  mbedtls_x509_crt_init(&in);
  buf[n] = 0;                          /* PEM is parsed as a string */
  const bool pem = strstr((const char *)buf, "-----BEGIN CERTIFICATE-----") != NULL;
  int rc = mbedtls_x509_crt_parse(&in, buf, pem ? n + 1 : n);
  const char *why = NULL;
  if (rc != 0 || in.raw.len == 0) why = "that is not a certificate (PEM or DER)";
  if (!g_ready) load();

  size_t total = 0;
  unsigned count = 0;
  for (const mbedtls_x509_crt *c = &g_chain; c && c->raw.len; c = c->next) { total += c->raw.len; count++; }
  for (const mbedtls_x509_crt *c = &in; !why && c && c->raw.len; c = c->next) {
    bool have = false;
    for (const mbedtls_x509_crt *o = &g_chain; o && o->raw.len; o = o->next)
      have |= o->raw.len == c->raw.len && memcmp(o->raw.p, c->raw.p, c->raw.len) == 0;
    if (have) continue;
    total += c->raw.len;
    if (c->raw.len > MAX_DER) why = "that certificate is too large";
    else if (++count > MAX_CERTS || total > MAX_TOTAL) why = "no room: delete a certificate first";
    else if (mbedtls_x509_crt_parse_der(&g_chain, c->raw.p, c->raw.len) != 0) why = "out of memory";
  }
  mbedtls_x509_crt_free(&in);
  if (!why && !save(&g_chain, -1)) why = "could not save the certificate";
  load();                              /* what is really in flash */
  web_forget();
  return why;
}

void certs_put(const uint8_t *p, uint16_t len) {
  ClaudeLinkCertPut q;
  if (len <= sizeof(q)) { bridge_send_err(CLE_BAD_REQUEST, 0, "short certificate"); return; }
  memcpy(&q, p, sizeof(q));
  const uint32_t n = len - (uint32_t)sizeof(q);
  if (q.offset == 0) {
    heap_caps_free(g_up);
    g_up = q.total && q.total <= MAX_UPLOAD ? heap_caps_malloc(q.total + 1u, MALLOC_CAP_SPIRAM) : NULL;
    g_up_len = q.total;
    g_up_next = 0;
  }
  if (!g_up) { bridge_send_err(CLE_BAD_REQUEST, 0, "certificate file too large"); return; }
  /* A piece sent twice (its answer got lost) is only acknowledged again. */
  if (q.total != g_up_len || q.offset > g_up_next || n > g_up_len - q.offset) {
    bridge_send_err(CLE_BAD_REQUEST, 0, "certificate pieces out of order");
    return;
  }
  if (q.offset == g_up_next) { memcpy(g_up + g_up_next, p + sizeof(q), n); g_up_next += n; }
  const char *why = NULL;
  if (g_up_next == g_up_len) why = add(g_up, g_up_len);
  if (why) bridge_send_err(CLE_BAD_REQUEST, 0, why);
  else bridge_send_result(g_count, 0, 0);
}

/* One line each: the name, a tab, and the last day it is valid. */
void certs_list(void) {
  if (!g_ready) load();
  uint32_t off = 0;
  for (const mbedtls_x509_crt *c = &g_chain; c && c->raw.len; c = c->next) {
    uint8_t out[4 + 200];
    char dn[256] = "";
    mbedtls_x509_dn_gets(dn, sizeof(dn), &c->subject);
    const char *cn = strstr(dn, "CN=");
    cn = cn ? cn + 3 : dn;
    int k = snprintf((char *)out + 4, sizeof(out) - 4, "%.*s\t%04d-%02d-%02d\n",
                     (int)(strcspn(cn, ",") > 120 ? 120 : strcspn(cn, ",")), cn,
                     c->valid_to.year, c->valid_to.mon, c->valid_to.day);
    memcpy(out, &off, 4);
    link_send(CLT_WEB_BODY, out, (uint16_t)(4 + k));
    off += (uint32_t)k;
  }
  bridge_send_result(g_count, 0, 0);
}

void certs_delete(const uint8_t *p, uint16_t len) {
  if (!g_ready) load();
  const unsigned which = len ? p[0] : 0xFE;
  if (which != 0xFF && which >= g_count) { bridge_send_err(CLE_BAD_REQUEST, 0, "no such certificate"); return; }
  mbedtls_x509_crt none;
  mbedtls_x509_crt_init(&none);
  bool ok = save(which == 0xFF ? &none : &g_chain, (int)which);
  load();
  web_forget();                        /* no resuming what it vouched for */
  if (ok) bridge_send_result(g_count, 0, 0);
  else bridge_send_err(CLE_INTERNAL, 0, "could not delete the certificate");
}
