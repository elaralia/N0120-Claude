/* lwipopts.h — lwIP configuration for the Pico W bridge.
 *
 * Based on the pico-examples "lwipopts_examples_common.h" for the
 * threadsafe-background arch, plus altcp_tls (mbedTLS) enabled for the HTTPS
 * client. NO_SYS=1 (no RTOS); lwIP is serviced by the cyw43_arch background
 * worker. If you switch to pico_cyw43_arch_lwip_poll, keep NO_SYS=1 and call
 * cyw43_arch_poll() in the main loop (the firmware already guards that path).
 */

#ifndef _LWIPOPTS_H
#define _LWIPOPTS_H

/* Common settings used in most pico_w examples ------------------------------ */
#define NO_SYS                      1
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0

/* Memory. mbedTLS needs a fair bit of lwIP pbuf/heap headroom. */
#define MEM_LIBC_MALLOC             0
#define MEM_ALIGNMENT               4
#if WITH_CAMERA
/* Image uploads keep the send window full of copied (PBUF_RAM) TLS records;
 * size the heap to hold a whole TCP_SND_BUF so writes are not starved. */
#define MEM_SIZE                    16000
#else
#define MEM_SIZE                    8000
#endif
#define MEMP_NUM_TCP_SEG            32
#define MEMP_NUM_ARP_QUEUE          10
#define PBUF_POOL_SIZE              24
#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_ICMP                   1
#define LWIP_RAW                    1
#define TCP_WND                     (8 * TCP_MSS)
#define TCP_MSS                     1460
#define TCP_SND_BUF                 (8 * TCP_MSS)
#define TCP_SND_QUEUELEN            ((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETCONN_FULLDUPLEX     0
#define LWIP_NETCONN_SEM_PER_THREAD 0
#define LWIP_SO_RCVTIMEO            0

#define LWIP_TCP                    1
#define LWIP_UDP                    1
#define LWIP_DNS                    1
#define LWIP_DHCP                   1
#define DHCP_DOES_ARP_CHECK         0
#define LWIP_DHCP_DOES_ACD_CHECK    0

#define LWIP_IPV4                   1
#define LWIP_IPV6                   0

/* altcp + TLS (mbedTLS) ----------------------------------------------------- */
#define LWIP_ALTCP                  1
#define LWIP_ALTCP_TLS             1
#define LWIP_ALTCP_TLS_MBEDTLS     1

/* Checksums done in software (Pico W has no hardware offload). */
#define LWIP_CHKSUM_ALGORITHM       3

/* Debug / stats off for a lean build. */
#define LWIP_STATS                  0
#define LWIP_STATS_DISPLAY          0
#define MEM_STATS                   0
#define SYS_STATS                   0
#define MEMP_STATS                  0
#define LINK_STATS                  0
#define LWIP_DEBUG                  0

#endif /* _LWIPOPTS_H */
