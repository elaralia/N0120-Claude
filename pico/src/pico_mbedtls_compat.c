/* pico_mbedtls_compat.c — bare-metal time source for mbedTLS 3.x on the Pico.
 *
 * mbedTLS 3.6 with MBEDTLS_HAVE_TIME needs mbedtls_ms_time() (used for TLS
 * session/handshake timing). There is no POSIX clock on bare metal, so we
 * declare MBEDTLS_PLATFORM_MS_TIME_ALT in mbedtls_config.h and provide the
 * function here, backed by the RP2040's free-running microsecond timer.
 *
 * This is a monotonic since-boot clock, not wall-clock time. That is fine for
 * handshake timeouts and session age; it does NOT provide real calendar time,
 * which matters only for certificate-validity checks — and this build does not
 * verify certificates (see mbedtls_config.h / README "TLS").
 */

#include "mbedtls/build_info.h"

#if defined(MBEDTLS_HAVE_TIME) && defined(MBEDTLS_PLATFORM_MS_TIME_ALT)

#include "mbedtls/platform_util.h"
#include "mbedtls/platform_time.h"
#include "pico/time.h"

mbedtls_ms_time_t mbedtls_ms_time(void) {
  return (mbedtls_ms_time_t)(to_us_since_boot(get_absolute_time()) / 1000);
}

/* mbedtls_time() replacement (MBEDTLS_PLATFORM_TIME_MACRO). Monotonic seconds
 * since boot; not wall-clock. Signature mirrors time(): optional out-param. */
long long pico_mbedtls_time_secs(long long *t) {
  long long secs = (long long)(to_us_since_boot(get_absolute_time()) / 1000000);
  if (t) *t = secs;
  return secs;
}

#endif
