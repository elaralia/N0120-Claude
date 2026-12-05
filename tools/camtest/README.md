# camtest: standalone Cam3660 test

This firmware tests the Stamp-S3Bat camera on its own, without the
calculator. It loops forever, printing to the USB-Serial-JTAG console, so you
can leave the Stamp plugged into a computer and read the results.

Each cycle captures, using the same XCLK-as-pixel-clock method as the bridge:
- 640×480 and 800×600 RGB565, compressed to JPEG on the ESP32
- 640×480, 1024×768, 1280×1024, 1600×1200 and 2048×1536 sensor JPEG

For each size it prints the frame count, sizes and timings. It then dumps one
JPEG as base64 between `IMG <tag> <bytes>` and `ENDIMG` lines.

## Run it

Disconnect the Stamp's BAT lead from the calculator. Put the Stamp in
download mode (GPIO0 low while connecting USB-C), then:

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x10000 tools/camtest/camtest.bin
```

Replug without holding GPIO0 so it boots, then capture the console. Opening
the port with DTR/RTS low avoids resetting the chip:

```bash
python3 -c "
import serial, sys, time
s = serial.Serial(); s.port = '/dev/ttyACM0'; s.dtr = False; s.rts = False; s.timeout = 0.5; s.open()
end = time.time() + 140
while time.time() < end:
    d = s.read(16384)
    if d: sys.stdout.write(d.decode('utf-8', 'replace'))
" > camtest.log
```

Extract the pictures:

```bash
python3 -c "
import base64
L = open('camtest.log', errors='replace').read().splitlines(); i = 0
while i < len(L):
    if L[i].startswith('IMG '):
        tag = L[i].split()[1]; b = []; i += 1
        while i < len(L) and L[i] != 'ENDIMG':
            if L[i] and not L[i].startswith(('I (', 'W (', 'E (', ' ', 'frame', 'cam_hal')): b.append(L[i].strip())
            i += 1
        open(tag + '.jpg', 'wb').write(base64.b64decode(''.join(b) + '=='))
    i += 1
"
```

When you're done, flash the bridge firmware again
(`flash/stamp-s3/claude_esp32.bin` at `0x10000`).

## Reading the results

- `RESULT ...: 5/5 frames` for every size means the camera, wiring and clock
  are fine.
- `init: ESP_ERR_NOT_SUPPORTED`: no sensor answered on SCCB. Reseat the BTB
  connector.
- `frame N: NONE`: no frames. Check that VSYNC (G42), HREF (G17) and the data
  lines toggle, and that XCLK (G46) is running.

## Build

```bash
cd tools/camtest
idf.py set-target esp32s3
idf.py build              # -> build/camtest.bin
```

You need ESP-IDF v5.4 or newer (v5.5 tested). `espressif/esp32-camera` is
fetched on the first build.
