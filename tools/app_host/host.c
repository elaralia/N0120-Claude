/* host.c — the calculator, as far as the apps need it, on a computer: drawn
 * text goes to stdout ("x y text"), key events come from stdin (one number a
 * line), and the serial line is a TCP connection (LINK=host:port). Used by
 * tools/qemu_test.py to run the real Claude app against the emulated Stamp. */
#include <eadk.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "uart.h"

/* ---- time ---- */
uint64_t eadk_timing_millis(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
void eadk_timing_msleep(uint32_t ms) { usleep(ms * 1000u); }
uint32_t eadk_random(void) { return (uint32_t)random(); }

/* ---- screen: text only ---- */
void eadk_display_draw_string(const char *s, eadk_point_t p, bool large, eadk_color_t fg, eadk_color_t bg) {
  (void)large; (void)fg; (void)bg;
  printf("%u %u %s\n", p.x, p.y, s);
}
void eadk_display_push_rect(eadk_rect_t r, const eadk_color_t *px) { (void)r; (void)px; }
void eadk_display_push_rect_uniform(eadk_rect_t r, eadk_color_t c) {
  (void)c;
  if (r.width == EADK_SCREEN_WIDTH && r.height == EADK_SCREEN_HEIGHT) printf("clear\n");
}
void eadk_display_pull_rect(eadk_rect_t r, eadk_color_t *px) { memset(px, 0, 2u * r.width * r.height); }
static uint8_t g_light = 100;
void eadk_backlight_set_brightness(uint8_t b) { g_light = b; }
uint8_t eadk_backlight_brightness(void) { return g_light; }

/* ---- keys: a number is an event; "down N" and "up N" hold a key ---- */
static uint64_t g_keys;
static char g_in[256];
static size_t g_in_n;

static int next_event(int wait_ms) {
  uint64_t end = eadk_timing_millis() + (uint64_t)(wait_ms > 0 ? wait_ms : 0);
  for (;;) {
    char *nl = memchr(g_in, '\n', g_in_n);
    if (nl) {
      *nl = 0;
      unsigned k;
      int ev = -1;
      if (sscanf(g_in, "down %u", &k) == 1) g_keys |= 1ull << k;
      else if (sscanf(g_in, "up %u", &k) == 1) g_keys &= ~(1ull << k);
      else ev = atoi(g_in);
      g_in_n -= (size_t)(nl + 1 - g_in);
      memmove(g_in, nl + 1, g_in_n);
      if (ev >= 0) return ev;
      continue;
    }
    uint64_t now = eadk_timing_millis();
    struct pollfd f = { 0, POLLIN, 0 };
    if (poll(&f, 1, now < end ? (int)(end - now) : 0) <= 0) return -1;
    ssize_t n = read(0, g_in + g_in_n, sizeof(g_in) - g_in_n);
    if (n <= 0) exit(0);
    g_in_n += (size_t)n;
  }
}

eadk_event_t eadk_event_get(int32_t *timeout) {
  fflush(stdout);
  uint64_t t0 = eadk_timing_millis();
  int e = next_event(*timeout);
  *timeout -= (int32_t)(eadk_timing_millis() - t0);
  if (e < 0) { *timeout = 0; return 0xFFFF; }
  return (eadk_event_t)e;
}

eadk_keyboard_state_t eadk_keyboard_scan(void) {
  struct pollfd f = { 0, POLLIN, 0 };
  if (memchr(g_in, '\n', g_in_n) == NULL && poll(&f, 1, 0) > 0) {
    ssize_t n = read(0, g_in + g_in_n, sizeof(g_in) - g_in_n);
    if (n > 0) g_in_n += (size_t)n;
  }
  unsigned k;
  char *nl;
  /* Only holds and releases; events wait for eadk_event_get. */
  while ((nl = memchr(g_in, '\n', g_in_n)) != NULL && (g_in[0] == 'd' || g_in[0] == 'u')) {
    if (sscanf(g_in, "down %u", &k) == 1) g_keys |= 1ull << k;
    if (sscanf(g_in, "up %u", &k) == 1) g_keys &= ~(1ull << k);
    g_in_n -= (size_t)(nl + 1 - g_in);
    memmove(g_in, nl + 1, g_in_n);
  }
  return g_keys;
}
/* ---- serial line ---- */
static int g_sock = -1;
static uint8_t g_rx[4096];
static size_t g_rx_n, g_rx_i;

static void line_open(void) {
  if (g_sock >= 0) return;
  char host[64];
  int port;
  const char *a = getenv("LINK");
  if (!a || sscanf(a, "%63[^:]:%d", host, &port) != 2) exit(2);
  struct sockaddr_in in = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
  inet_pton(AF_INET, host, &in.sin_addr);
  g_sock = socket(AF_INET, SOCK_STREAM, 0);
  if (connect(g_sock, (struct sockaddr *)&in, sizeof(in)) != 0) { perror("LINK"); exit(2); }
  int one = 1;
  setsockopt(g_sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

bool uart_present(void) { line_open(); return true; }
int uart_read_byte(uint8_t *out) {
  line_open();
  if (g_rx_i == g_rx_n) {
    struct pollfd f = { g_sock, POLLIN, 0 };
    fflush(stdout);
    if (poll(&f, 1, 1) <= 0) return 0;
    ssize_t n = read(g_sock, g_rx, sizeof(g_rx));
    if (n <= 0) exit(3);
    g_rx_n = (size_t)n;
    g_rx_i = 0;
  }
  *out = g_rx[g_rx_i++];
  return 1;
}
void uart_flush_rx(void) { uint8_t b; while (uart_read_byte(&b)) {} }
void uart_write_byte(uint8_t b) { uart_write(&b, 1); }
void uart_write(const uint8_t *d, size_t n) { line_open(); if (write(g_sock, d, n) < 0) exit(3); }
bool uart_send_frame(const uint8_t *d, size_t n) { uart_write(d, n); return true; }
bool uart_single_wire(void) { return false; }
int uart_echo_mode(void) { return -1; }
unsigned uart_collisions(void) { return 0; }
unsigned uart_restores(void) { return 0; }
/* TCP has no speed; the emulator keeps talking whatever the setting. */
static unsigned g_times = 1;
void uart_set_speed(unsigned times) { g_times = times; }
unsigned uart_speed(void) { return g_times; }
