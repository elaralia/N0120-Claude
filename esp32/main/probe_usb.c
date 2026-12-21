/* probe_usb.c — see probe_usb.h. */
#include "probe_usb.h"
#include "link_uart.h"
#include "pm1.h"
#include "dap_config.h"
#include "dap.h"

#include <stdio.h>
#include <string.h>

#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "driver/uart.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "esp_system.h"
#include "soc/rtc_cntl_reg.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "probe";

/* compat_gpio.c: input+output pin setup shared with the bridge's swd.c */
void compat_gpio_init(unsigned pin);

#define CALC_UART ((uart_port_t)BOARD_CALC_UART_NUM)

/* ------------------------------------------------------------------------ */
/* Descriptors                                                              */
/* ------------------------------------------------------------------------ */
enum { ITF_DAP = 0, ITF_CDC_CTRL, ITF_CDC_DATA, ITF_COUNT };

#define EP_DAP_OUT    0x01
#define EP_DAP_IN     0x81
#define EP_CDC_OUT    0x02
#define EP_CDC_IN     0x82
#define EP_CDC_NOTIF  0x83

enum { STR_LANGID = 0, STR_MANUF, STR_PRODUCT, STR_SERIAL, STR_DAP_ITF, STR_CDC_ITF, STR_COUNT };

char probe_serial_number[16];   /* also DAP_CONFIG_SER_NUM_STR */

static const char *s_strings[STR_COUNT] = {
  [STR_LANGID]  = (const char[]){ 0x09, 0x04 },          /* English (US) */
  [STR_MANUF]   = "N0120-Claude",
  [STR_PRODUCT] = "Stamp-S3Bat CMSIS-DAP",
  [STR_SERIAL]  = probe_serial_number,
  /* OpenOCD/pyOCD find a CMSIS-DAP v2 interface by "CMSIS-DAP" in its name. */
  [STR_DAP_ITF] = "Stamp-S3Bat CMSIS-DAP",
  [STR_CDC_ITF] = "Calculator UART",
};

static const tusb_desc_device_t s_device = {
  .bLength            = sizeof(tusb_desc_device_t),
  .bDescriptorType    = TUSB_DESC_DEVICE,
  .bcdUSB             = 0x0210,              /* 2.1: lets Windows ask for the BOS */
  .bDeviceClass       = TUSB_CLASS_MISC,     /* composite with an IAD (CDC) */
  .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
  .bDeviceProtocol    = MISC_PROTOCOL_IAD,
  .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
  .idVendor           = TINYUSB_ESPRESSIF_VID,
  .idProduct          = 0x4011,              /* esp_tinyusb's default PID for CDC + vendor */
  .bcdDevice          = 0x0100,
  .iManufacturer      = STR_MANUF,
  .iProduct           = STR_PRODUCT,
  .iSerialNumber      = STR_SERIAL,
  .bNumConfigurations = 1,
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_VENDOR_DESC_LEN + TUD_CDC_DESC_LEN)

static const uint8_t s_fs_config[] = {
  TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_TOTAL_LEN, 0, 100),
  TUD_VENDOR_DESCRIPTOR(ITF_DAP, STR_DAP_ITF, EP_DAP_OUT, EP_DAP_IN, 64),
  TUD_CDC_DESCRIPTOR(ITF_CDC_CTRL, STR_CDC_ITF, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, 64),
};

/* ---- BOS + Microsoft OS 2.0: bind WinUSB to the CMSIS-DAP interface ---- */
#define VENDOR_REQUEST_MICROSOFT 0x01
#define MS_OS_20_DESC_LEN        0xB2
#define BOS_TOTAL_LEN            (TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN)

static const uint8_t s_bos[] = {
  TUD_BOS_DESCRIPTOR(BOS_TOTAL_LEN, 1),
  TUD_BOS_MS_OS_20_DESCRIPTOR(MS_OS_20_DESC_LEN, VENDOR_REQUEST_MICROSOFT),
};

static const uint8_t s_ms_os_20[] = {
  /* set header: length, type, Windows version (8.1+), total length */
  U16_TO_U8S_LE(0x000A), U16_TO_U8S_LE(MS_OS_20_SET_HEADER_DESCRIPTOR),
  U32_TO_U8S_LE(0x06030000), U16_TO_U8S_LE(MS_OS_20_DESC_LEN),
  /* configuration subset header */
  U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_CONFIGURATION), 0, 0,
  U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A),
  /* function subset header: the CMSIS-DAP interface only */
  U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_FUNCTION), ITF_DAP, 0,
  U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A - 0x08),
  /* compatible ID: WINUSB */
  U16_TO_U8S_LE(0x0014), U16_TO_U8S_LE(MS_OS_20_FEATURE_COMPATBLE_ID),
  'W', 'I', 'N', 'U', 'S', 'B', 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  /* registry property: DeviceInterfaceGUIDs = the usual CMSIS-DAP v2 GUID */
  U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A - 0x08 - 0x08 - 0x14),
  U16_TO_U8S_LE(MS_OS_20_FEATURE_REG_PROPERTY),
  U16_TO_U8S_LE(0x0007), U16_TO_U8S_LE(0x002A),   /* REG_MULTI_SZ, name length */
  'D',0,'e',0,'v',0,'i',0,'c',0,'e',0,'I',0,'n',0,'t',0,'e',0,'r',0,'f',0,'a',0,'c',0,'e',0,
  'G',0,'U',0,'I',0,'D',0,'s',0,0,0,
  U16_TO_U8S_LE(0x0050),                           /* data length */
  '{',0,'C',0,'D',0,'B',0,'3',0,'B',0,'5',0,'A',0,'D',0,'-',0,'2',0,'9',0,'3',0,'B',0,'-',0,
  '4',0,'6',0,'6',0,'3',0,'-',0,'A',0,'A',0,'3',0,'6',0,'-',0,'1',0,'A',0,'A',0,'E',0,'4',0,
  '6',0,'4',0,'6',0,'3',0,'7',0,'7',0,'6',0,'}',0,0,0,0,0,
};
_Static_assert(sizeof(s_ms_os_20) == MS_OS_20_DESC_LEN, "MS OS 2.0 descriptor size");

uint8_t const *tud_descriptor_bos_cb(void) { return s_bos; }

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
  if (stage != CONTROL_STAGE_SETUP) return true;
  if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_VENDOR &&
      request->bRequest == VENDOR_REQUEST_MICROSOFT && request->wIndex == 7) {
    return tud_control_xfer(rhport, request, (void *)(uintptr_t)s_ms_os_20, MS_OS_20_DESC_LEN);
  }
  return false;   /* stall anything else */
}

/* ------------------------------------------------------------------------ */
/* CMSIS-DAP over the vendor interface (unbuffered: one packet per callback) */
/* ------------------------------------------------------------------------ */
#if CFG_TUD_API_V0_19_COMPAT
void tud_vendor_rx_cb(uint8_t idx, const uint8_t *buffer, uint16_t bufsize)
#else
void tud_vendor_rx_cb(uint8_t idx, const uint8_t *buffer, uint32_t bufsize)
#endif
{
  if (!buffer || bufsize == 0) return;
  static uint8_t req[DAP_CONFIG_PACKET_SIZE], resp[DAP_CONFIG_PACKET_SIZE];
  size_t n = bufsize < sizeof(req) ? bufsize : sizeof(req);
  memcpy(req, buffer, n);
  int rn = dap_process_request(req, (int)n, resp, sizeof(resp));
  if (rn > 0) {
    /* Unbuffered (sdkconfig: vendor RX/TX bufsize 0): this copies into the
     * endpoint buffer and starts the IN transfer itself. The host only sends
     * the next request after reading this response, so the endpoint is free. */
    tud_vendor_n_write(idx, resp, (uint32_t)rn);
#if CFG_TUD_VENDOR_TXRX_BUFFERED
    tud_vendor_n_write_flush(idx);
#endif
  }
}

/* ------------------------------------------------------------------------ */
/* Host attach / detach                                                     */
/* ------------------------------------------------------------------------ */
static volatile bool s_attached;
static volatile bool s_probe_mode;
static volatile bool s_console;       /* CDC speaks the calculator's protocol */
static volatile bool s_touch, s_download;

static void usb_event(tinyusb_event_t *event, void *arg) {
  (void)arg;
  switch (event->id) {
    case TINYUSB_EVENT_ATTACHED: s_attached = true; break;
    case TINYUSB_EVENT_DETACHED:
      s_attached = false;
      if (s_probe_mode) esp_restart();   /* back to bridge mode, fresh bring-up */
      break;
    default: break;   /* suspend/resume: a sleeping host is still attached */
  }
}

bool probe_usb_host_attached(void) { return s_attached; }

/* ---- the serial port's other uses, chosen by its speed ----
 * 1200 baud, then closed   restart in the chip's USB download mode, as
 *                          Arduino boards do: esptool works with no button
 * PROBE_CONSOLE_BAUD       the port carries link frames to the bridge itself,
 *                          as if it were the calculator (tools/bridge_usb.py)
 * anything else            raw bytes to and from the calculator's UART */
static void cdc_coding(int itf, cdcacm_event_t *event) {
  (void)itf;
  const uint32_t baud = event->line_coding_changed_data.p_line_coding->bit_rate;
  s_touch = baud == 1200;
  s_console = baud == PROBE_CONSOLE_BAUD;
}

static void cdc_state(int itf, cdcacm_event_t *event) {
  (void)itf;
  if (s_touch && !event->line_state_changed_data.dtr) s_download = true;
}

void probe_usb_download_mode(void) {
  /* The ROM sees this after the restart and stays in download mode. */
  REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
  tud_disconnect();
  vTaskDelay(pdMS_TO_TICKS(100));
  /* Hand the USB pins back to the built-in USB serial/JTAG port. */
  CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, RTC_CNTL_SW_HW_USB_PHY_SEL |
                      RTC_CNTL_SW_USB_PHY_SEL | RTC_CNTL_USB_PAD_ENABLE);
  esp_restart();
}

/* ---- CDC <-> calculator UART ---- */
static void cdc_rx(int itf, cdcacm_event_t *event) {
  (void)event;
  if (!s_probe_mode) return;            /* bridge still owns the UART */
  uint8_t buf[64];
  size_t n = 0;
  while (tinyusb_cdcacm_read((tinyusb_cdcacm_itf_t)itf, buf, sizeof(buf), &n) == ESP_OK && n) {
    if (s_console) link_usb_rx(buf, n);
    else uart_write_bytes(CALC_UART, buf, n);
    n = 0;
  }
}

void probe_usb_start(void) {
  uint8_t mac[6] = {0};
  esp_efuse_mac_get_default(mac);
  snprintf(probe_serial_number, sizeof(probe_serial_number), "%02X%02X%02X%02X%02X%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

  compat_gpio_init(BOARD_SWCLK_PIN);   /* input+output, released until DAP_Connect */
  compat_gpio_init(BOARD_SWDIO_PIN);
  dap_init();

  tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG(usb_event);
  cfg.descriptor.device = &s_device;
  cfg.descriptor.full_speed_config = s_fs_config;
  cfg.descriptor.string = s_strings;
  cfg.descriptor.string_count = STR_COUNT;
  if (tinyusb_driver_install(&cfg) != ESP_OK) { ESP_LOGE(TAG, "TinyUSB install failed"); return; }

  tinyusb_config_cdcacm_t acm = {
    .cdc_port = TINYUSB_CDC_ACM_0,
    .callback_rx = cdc_rx,
    .callback_line_state_changed = cdc_state,
    .callback_line_coding_changed = cdc_coding,
  };
  if (tinyusb_cdcacm_init(&acm) != ESP_OK) ESP_LOGE(TAG, "CDC init failed");
}

void probe_usb_run(link_dispatch_fn console) {
  ESP_LOGI(TAG, "USB host attached: probe mode (CMSIS-DAP + calculator UART)");
  link_pause_for_probe();
  uart_flush_input(CALC_UART);
  s_probe_mode = true;
  if (!s_attached) esp_restart();       /* raced with an unplug */

  /* The USB DETACHED event (usb_event callback) handles the transition back
   * to bridge mode.  An earlier version also checked pm1_on_external_power()
   * here, but that fires when the calculator battery is the main supply —
   * which is the normal case — causing an immediate restart loop. */
  uint8_t buf[256];
  bool in_console = false;
  for (;;) {
    if (s_download) probe_usb_download_mode();
    if (s_console != in_console) {
      in_console = s_console;
      link_use_usb(in_console);
      if (!in_console) uart_flush_input(CALC_UART);
    }
    if (in_console) {
      link_poll(console, NULL);
      vTaskDelay(1);
      continue;
    }
    int n = uart_read_bytes(CALC_UART, buf, sizeof(buf), pdMS_TO_TICKS(20));
    if (n > 0 && tinyusb_cdcacm_initialized(TINYUSB_CDC_ACM_0)) {
      tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, buf, (size_t)n);
      tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
    }
  }
}
