# fpvDROID web on macOS, with Docker

This runs [fpvDROID](https://github.com/Auburn/fpvDROID)'s analog FPV receiver as a web app on a Mac. Docker builds
it and serves it. The app itself runs in Chrome or Edge, which reaches the USB Wi-Fi adapter over WebUSB.

It also adds an **ELRS 2.4 GHz monitor**: the same adapter, tuned to 2.4 GHz, finds ExpressLRS control links and
shows their packet rate, modulation, channels and signal level ([below](#elrs-24-ghz-monitor)).

```
 Docker (build + serve)                  Chrome / Edge on the Mac
 ┌──────────────────────────┐  http://   ┌───────────────────────────────────────────┐   WebUSB   ┌──────────────┐
 │ emsdk: C++ → .wasm       │ localhost  │ app.js (UI) + worker.js                   │ ─────────► │ RTL8812BU    │
 │ node: serve.mjs + COOP/  │ ─────────► │ fpvdroid.wasm: decoder, radio, wifi-sdr,  │            │ USB adapter  │
 │       COEP headers       │   :8080    │ devourer, libusb (WebUSB backend)         │            └──────────────┘
 └──────────────────────────┘            └───────────────────────────────────────────┘
```

The container does not use USB at all. Docker Desktop on macOS cannot pass USB devices into a container, so the
adapter is reached by the browser instead.

## ⚠️ Adapter: the ALFA AWUS036ACH will not work

The AWUS036ACH uses the **RTL8812AU** chip (Realtek "Jaguar1"). fpvDROID needs the **RTL8812BU** (Jaguar2). The two
chips have similar names, but they are not close enough for this app:

- fpvDROID does not receive Wi-Fi packets. It uses the chip as a software radio: it reads raw radio samples
  (I/Q) and decodes the analog video signal from them.
- Those samples come from a logic-analyser block in the RTL8822B baseband. A small program loaded onto the chip's
  MIPS CPU sends them over USB.
- The RTL8812AU has **no logic-analyser block**, and its CPU is a different one. The wifi-sdr project says so
  ("Not supported: the RTL8812AU (`0bda:8812`) … have no LA block"), and so does devourer's
  `docs/la-capture.md`. Writing new software cannot add the missing block.

If you choose an AWUS036ACH in the browser's device chooser, the page now says this (`patches/web-0001-rtl8812au-notice.patch`).

**Adapters that work:** any RTL8812BU that reports `0bda:b812` (for example the Comfast CF-812AC), the TP-Link
Archer T4U v3 (`2357:0115`), the T3U (`2357:012d`) or the T3U Plus (`2357:0138`; confirmed working with this
setup on an Apple Silicon Mac). Plug it into a USB 3 port.

## Run

1. Install and start Docker Desktop.
2. `./start-macos.sh`
   (the same as `docker compose up -d --build`, then opening http://localhost:8080 in Chrome).
3. Plug in the adapter, click **Connect**, choose it, and allow access.

The first build compiles everything under x86 emulation and takes a while: expect 10–30 minutes on an Apple
Silicon Mac. Later starts take seconds.

Stop it with `docker compose down`.

### Notes

- Use **Chrome or Edge**. Safari and Firefox have no WebUSB.
- Open it as **`http://localhost:8080`**. WebUSB needs a secure context, and `localhost` counts as one; a LAN IP over
  plain HTTP does not. The port is bound to `127.0.0.1` only.
- The web version watches at **20 MS/s** (the most WebUSB carries), so **analog video only**. HDZero needs 40 MS/s,
  which only the Android app reaches.
- macOS needs no driver setup.
- To build a different fpvDROID commit: `docker compose build --build-arg FPVDROID_REF=<commit>`. The patches may
  then need updating.

## ELRS 2.4 GHz monitor

Click **ELRS 2.4 GHz** on the start card (or the **ELRS 2.4** button while watching video). The adapter leaves the
video receiver and listens at 2.4 GHz; **Back to video** returns to it.

What it shows:

- **Spectrum and waterfall** of 2398–2486 MHz, relative to the adapter's noise floor, with Wi-Fi channels 1, 6 and
  11 marked. **Watch** listens to one 18 MHz window (choose it with the Window slider); **Sweep band** steps through
  the whole band in four windows.
- **The ELRS link**, once it has heard enough packets (2–6 s): packet rate (50, 150, 250, 333, 500 Hz, or F500 /
  F1000), modulation (LoRa and its spreading factor and bandwidth, or FLRC), airtime, packets heard per second,
  channels heard and their spacing, signal over the noise floor, and a second power level when it hears both ends of
  the link (handset and receiver telemetry).
- **Capture 0.5 s** saves raw I/Q of the window (`.cs16`: int16 I,Q, and a `.json` with the frequency and the link
  found) for decoding offline.

How it finds a link (`elrs/elrs_detect.h`): 256-point FFTs (12.8 µs each) find narrow bursts and follow each one
for its length. A LoRa packet's centre climbs steadily and wraps once per symbol, which gives its chirp slope and
symbol time, and so its bandwidth and spreading factor. ELRS sends on a fixed time grid while it hops, so the
packets' start times line up on its packet period, whichever channels the window happens to hear. Bluetooth and
Wi-Fi don't.

Limits:

- A 20 MS/s window covers about a quarter of ELRS's 80 MHz, so it hears about a quarter of the packets. That is
  plenty for recognising the link, but not for counting packet loss.
- **Packet contents are not decoded** (sticks, switches, telemetry values). That needs LoRa/FLRC demodulation plus
  your binding phrase to follow the hop sequence and check the CRC. The captures are there to build and check that
  against your own link.
- Signal levels are relative: the chip has no calibrated power reading. **Auto** gain (on by default) turns the
  gain down while a strong signal overloads the adapter (a handset right next to it), and back up when it's quiet.
- A link stays on the card for 5 s after the last analysis that found it ("last heard … ago"), so it doesn't
  flicker when the evidence is borderline.
- 900 MHz ELRS is out of reach: the adapter covers 2.4 and 5 GHz only.

Tests (no hardware): `elrs/tests/elrs_sim_test.cpp` simulates a 20 MS/s window with a hopping ELRS link (LoRa
SF5–SF8 at 500/250/150/50 Hz, FLRC at 1000/500 Hz, a weak link, a handset 60 dB over the noise), Bluetooth, Wi-Fi
and noise:

```sh
c++ -std=c++20 -O2 -Ielrs elrs/tests/elrs_sim_test.cpp elrs/elrs_detect.cpp -o /tmp/elrs_sim_test && /tmp/elrs_sim_test
```

All 30 cases pass. The detector takes about 30 % of one core at 20 MS/s (native; somewhat more in WebAssembly). It has
not been tried on a real ELRS transmitter yet.

## Files

| File | What it does |
|---|---|
| `Dockerfile` | Stage 1: Emscripten 4.0.12 (the version fpvDROID pins), checks out fpvDROID at a fixed commit with its submodules, applies `patches/`, runs fpvDROID's own `scripts/build-web.sh`. Stage 2: Node 22 Alpine serving the site. |
| `docker/serve.mjs` | Static server with the COOP/COEP headers that WebAssembly threads need, plus `/healthz`. |
| `docker-compose.yml` | One service on `127.0.0.1:8080`. |
| `start-macos.sh` | Builds and starts the container, waits for it, opens Chrome/Edge. |
| `patches/web-0001-rtl8812au-notice.patch` | Tells RTL8812AU users (such as AWUS036ACH owners) why their adapter cannot work. |
| `patches/web-0002-elrs-monitor.patch` | Adds the ELRS monitor to fpvDROID's web build: its commands and 10 Hz updates (`web/fpvdroid_web.cpp`), its sources (`web/CMakeLists.txt`), the capture relay (`worker.js`), the ELRS screen's markup (`index.html`) and the hooks in `app.js`. |
| `elrs/` | The ELRS detector (`elrs_detect.*`), the 2.4 GHz monitor around wifi-sdr's `Receiver` (`elrs_monitor.*`), and the simulation test. |
| `web-overlay/site/` | The ELRS screen: `elrs.js`, `elrs.css`. |

License: fpvDROID is GPL-2.0, and so is anything built from it here.
