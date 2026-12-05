# Stamp-S3 bridge firmware with the Cam3660 PCLK workaround

This Cam3660 module's PCLK line is shorted to GND, so the sensor's
pixel clock never reaches GPIO13. `cam_esp.c` works around it:

1. It switches off the sensor's PCLK pad output (OV3660 0x3017 bit 4),
   so the sensor stops driving into the short.
2. It sets the sensor PLL so that PCLK equals XCLK: 10 MHz XCLK,
   160 MHz VCO, 40 MHz SYSCLK, PCLK divider 8.
3. It reads XCLK (GPIO46) back through its own pad into the LCD_CAM
   PCLK input.

Photos are 1600x1200 sensor JPEG, about 80 KB each.

`firmware.patch` applies on top of commit `cabe12b`
(branch `claude/dreamy-hypatia-a8o9is`). It is the earlier diagnostic
patch with the pin-scan diagnostics removed and the workaround added.

Flash the app only, which keeps the NVS settings (API key, Wi-Fi):

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x10000 claude_esp32.bin
```
