/* mbedtls_config.h — minimal mbedTLS configuration for a TLS 1.2 client on the
 * Pico W, talking to api.anthropic.com over altcp_tls.
 *
 * Based on the pico-examples tls_client configuration. It enables TLS 1.2 with
 * the ECDHE-RSA / ECDHE-ECDSA + AES-GCM / ChaCha20 suites that api.anthropic.com
 * negotiates, plus SNI (required — the API is a virtual host).
 *
 * SECURITY NOTE: the firmware creates the TLS config with a NULL CA bundle, so
 * the server certificate is NOT verified (MBEDTLS_SSL_VERIFY_NONE in practice).
 * This is called out in claude_api.c and the README. To verify properly, embed
 * the ISRG Root X1 (Let's Encrypt) or the Anthropic chain's root and pass it to
 * altcp_tls_create_config_client(). The crypto primitives required for
 * verification (RSA/ECDSA/SHA) are all enabled below, so turning it on is just a
 * matter of supplying the CA and setting authmode REQUIRED.
 */

#ifndef MBEDTLS_CONFIG_H
#define MBEDTLS_CONFIG_H

/* System support. */
#define MBEDTLS_HAVE_ASM
/* mbedTLS 3.x hides many struct members behind MBEDTLS_PRIVATE(). The Pico
 * SDK's lwIP altcp_tls_mbedtls port reads a few of them (ssl_context.out_left,
 * ssl_session.start), so private access must be allowed for it to compile. */
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT          /* Pico provides a hw entropy alt */
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
/* The SDK's altcp_tls_mbedtls port references mbedtls_ssl_session.start, which
 * only exists with MBEDTLS_HAVE_TIME. Only used for session timestamps (we do
 * not do session resumption). We supply the clock ourselves (bare metal has no
 * POSIX time): MBEDTLS_PLATFORM_MS_TIME_ALT -> mbedtls_ms_time() in
 * pico_mbedtls_compat.c, and a monotonic mbedtls_time() via the macro below. */
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#define MBEDTLS_PLATFORM_TIME_TYPE_MACRO   long long
#define MBEDTLS_PLATFORM_TIME_MACRO        pico_mbedtls_time_secs
/* declared here so every mbedTLS TU sees the prototype; defined in the compat. */
long long pico_mbedtls_time_secs(long long *t);

/* mbedTLS modules. */
#define MBEDTLS_AES_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_CCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_ERROR_C
#define MBEDTLS_GCM_C
#define MBEDTLS_MD_C
#define MBEDTLS_MD5_C
#define MBEDTLS_OID_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_RSA_C
#define MBEDTLS_SHA1_C
#define MBEDTLS_SHA224_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_POLY1305_C

/* TLS options: TLS 1.2 only, SNI support. */
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_MAX_CONTENT_LEN            16384

/* Key exchanges needed for the common Anthropic/CDN cipher suites. */
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED

/* Elliptic curves. */
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED

/* Misc hardening / size. */
#define MBEDTLS_AES_FEWER_TABLES
#define MBEDTLS_SSL_OUT_CONTENT_LEN            4096

/* NOTE: do NOT include "mbedtls/check_config.h" here. mbedTLS 3.x includes it
 * automatically from build_info.h at the correct point (after the derived
 * MBEDTLS_MD_CAN_* macros are set); a manual include runs the checks too early
 * and reports spurious "not all prerequisites" errors. */

#endif /* MBEDTLS_CONFIG_H */
