# Free-DAP core (vendored)

`dap.c` and `dap.h` are copied **unmodified** from Alex Taradov's
[Free-DAP](https://github.com/ataradov/free-dap), commit `49a30aa350828b6ce16c09620c8d65985a7fdda8`,
under the BSD-3-Clause licence in `LICENSE` (compatible with this project's
GPL-3.0).

The board-specific part, `../dap_config.h`, is ours: it maps Free-DAP's pin
and delay hooks onto the Stamp-S3Bat's SWD pins (G5/G6). USB transport and
descriptors live in `../probe_usb.c`.
