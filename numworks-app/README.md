# NumWorks N0120: the "Claude" app

This is the calculator half of the project: an
[EADK](https://github.com/numworks/epsilon-sample-app-c) external app (`.nwa`).
It talks over the calculator's UART to a bridge board, by default the M5Stack
Stamp-S3Bat (`../esp32/`), which does the Wi-Fi, the Claude API and the
camera. See the [root README](../README.md) for the whole setup.

## Menu

| Item | What it does |
|---|---|
| **Connect bridge** | The app connects by itself when it starts (up to 25 tries, about 40 s, so a sleeping Stamp has time to wake; **Back** skips it). This item connects again by hand (HELLO/PING, up to 20 tries). On success it sends any [baked-in defaults](#baked-in-key-and-wi-fi). |
| **Ask Claude** | Type a prompt on the keypad. The reply is shown in a scrolling console once it has fully arrived. An attached photo goes with it; with a photo, an empty prompt asks Claude to solve it (or, in Next step mode, for your next step). |
| **Take photo** | The bridge captures a 1600×1200 JPEG and the app shows a 160×120 preview. **EXE** attaches it, **DEL** retakes, **Back** discards. Only in camera builds. |
| **Mode** | How Claude answers; see [Modes](#modes). The input title shows the mode. |
| **Wi-Fi setup** | Scan, pick a network, enter the password. The bridge stores it. |
| **Set API key** | Enter your Anthropic key (masked). It's sent to and kept on the bridge, never on the calculator. |
| **Choose model** | Sonnet 5.5 (`claude-sonnet-5-5`, the default), Opus 5.5 (`claude-opus-5-5`), Fable 5.2 (`claude-fable-5-2`, the most capable and dearest: it always thinks first, so it gets 8192 tokens and longer waits), Haiku 5.5 (`claude-haiku-5-5`), or a custom id. For Sonnet 5.5, Opus 5.x and Fable 5.x the bridge asks for the server-side refusal fallback (`"fallbacks":"default"` with the `server-side-fallback-2026-07-01` beta), so a request a safety filter declines is retried on another model; if the API rejects that option it retries once without it. A reply that is still declined ends with "[Claude declined this request.]" |
| **Status** | Wi-Fi phase, SSID and IP. |
| **Text size** | Big (the default: 28-pixel lines, 22 characters by 8 rows on stock Epsilon) or normal. Diagnostics, the bridge log and the photo screen always use normal size. |
| **Bridge log** | The last 64 log lines from the bridge: warnings, errors and camera messages, sent as `CLT_LOG` frames. |
| **UART diagnostics** | USART registers, error counters (PE/FE/NE/ORE), bytes received and the last 16 bytes. **OK** sends HELLO+PING. **1** runs a 2000-byte baud test, which should report about 116000 baud. |
| **Quit** | Leave the app. |

## Modes

The app sends a mode number with each question, and the bridge turns it into
the request's system prompt (`../shared/claude_prompts.h`, so changing a
prompt means rebuilding the Stamp firmware). Every mode asks for short,
plain-text answers with maths written as `x^2`, `sqrt(x)`, `3/4`.

| Mode | What Claude does |
|---|---|
| **Solve** (the default) | Solves the whole problem in short numbered steps, about one mark each, and ends with `Answer: ...`. |
| **Next step** | Checks your working so far (from the photo or what you type), says where any mistake is, and gives only the next step. |
| **Calculator** | Restates the question, then gives numbered steps that say which app to use and what to type, and an `Answer:` line. After that it lists every calculation it used as `C` lines (storing values with →), graphs as `G y=...` lines and equations or systems as `E` lines. When you leave the app (Back, Quit or Home), the calculations are added to the **Calculation** history (they appear the next time you open it, run as if typed), the graphs to **Grapher** and the equations to **Equations**, replacing its list. The question and the worked answer stay readable in Notes (**Shift** then **Ans**) under "Claude: last answer". Needs the patched Epsilon in [`../epsilon-patches/`](../epsilon-patches/); a stock Epsilon ignores them. Lines that don't parse or can't be plotted are skipped. |
| **Online CAS** | Claude works the answer out by running Python (SymPy, and mpmath, NumPy, SciPy or networkx when they suit) with the API's server-side code execution tool (`code_execution_20260521`), instead of by hand: exact algebra, calculus, transforms, recurrences, number theory, optimisation and so on. It replies with the result first (exact, then a decimal), a line or two on the method, and `C`/`G`/`E` lines that go to Calculation, Grapher and Equations as in Calculator mode. Slower and dearer than the other modes: the request can take a minute or more (the app waits up to 200 s between pieces of the reply, the bridge 180 s), uses up to 8192 tokens, and the Python sandbox's running time is billed too. If Python needs too many rounds, the API stops early (`pause_turn`) and the app says so; ask a smaller question. |
| **Chat** | Short, direct answers to anything. |

The mode resets to Solve when the app restarts.

## How it reaches the UART

An EADK app runs unprivileged, and the MPU blocks the peripheral registers, so
the app can't switch a USART on by itself. Something privileged has to do
that first:

- **Default: the patched LibreCalc bootloader** (`../bootloader-patches/`).
  Before starting Epsilon, it configures USART1 on PB6/PB7 at 115200 baud and
  sets MPU region 8 to give unprivileged read/write access over the USART1
  register page. Epsilon only uses regions 0–7, so the window survives.
- **Alternative: the Pico bridge over SWD** (`../pico/src/swd_bringup.c`).

The app then polls the USART data registers (`src/uart.c`). Epsilon's sleep
can switch USART1 off; the app notices (every register reads 0, or the pins
lost their function) and redoes the bootloader's set-up, through two more
MPU windows the bootloader opens over RCC and GPIOB. With an older
bootloader that lacks them, the attempt faults, Epsilon restarts and the
bootloader sets the USART up again. When it first
finds the USART enabled, it turns on the USART's **FIFO**. Without it, the
receive register holds a single byte and polling overruns partway through
every frame. It also clears line errors as it reads. The USART instance,
pins and register offsets come from
[`../shared/target_n0120.h`](../shared/target_n0120.h).

If nothing has opened the window, the first register read faults and Epsilon
restarts the app. The app checks `uart_present()` before using the UART, and
tells you if the USART isn't up.

## Build

You need:
- `arm-none-eabi-gcc`, the Arm GNU toolchain
- Node.js. `nwlink` 1.0.0 is fetched by `npx`.

```bash
make build            # output/app.nwa, with the camera screen
make CAMERA=0 build   # without the camera screen (e.g. a Pico with no camera)
make BIG_TEXT=0 build # start with normal-size text
make SINGLE_WIRE=1 build  # for the single-wire bootloader
make run              # build, then install over USB with `nwlink install-nwa`,
                      # with ../reboot-app if it's built
make clean
```

To install, connect the calculator over USB with Epsilon running. If you've
already built the app:

```bash
npx --yes -- nwlink@1.0.0 install-nwa output/app.nwa
```

You can also upload `output/app.nwa` at my.numworks.com.

If you're offline and `nwlink` is already in the npx cache:

```bash
make build NWLINK='npx --offline --yes -- nwlink@1.0.0'
```

### Baked-in key and Wi-Fi

```bash
cp src/defaults.h.example src/defaults.h
```

Fill in `DEFAULT_API_KEY`, `DEFAULT_WIFI_SSID` and `DEFAULT_WIFI_PSK`, then
rebuild. The app picks the file up with `__has_include`. After a successful
**Connect bridge**, it sends the key, and sends the Wi-Fi network if the
bridge isn't already connected.

`src/defaults.h` is gitignored. Never commit it. Anyone with the `.nwa` can
read the values out of it.

## Layout

| File | Purpose |
|---|---|
| `src/main.c` | App flow: menu, connect, each screen, diagnostics, log viewer, defaults push. |
| `src/ui.c/.h` | Screen drawing (big text is the font scaled up from a read-back), keypad-to-ASCII text entry, word-wrapped scrolling console. |
| `src/link.c/.h` | Message layer over the shared framing: send, pump, handshake. Also keeps the `CLT_LOG` ring buffer. |
| `src/uart.c/.h` | Polled USART access: FIFO enable, error clearing, bringing the USART back after sleep, single-wire sending. |
| `src/defaults.h.example` | Template for the optional baked-in credentials. |
| `src/icon.png` | 55×56 app icon. |
| `tools/nwlink-shim.js` | Workaround for running the old `nwlink@0.0.16` on Node 21 or newer. Not needed with the default `nwlink@1.0.0`. |

The wire protocol and the target register map are shared with the bridge
firmware in [`../shared/`](../shared/).
