# fpvDROID for macOS (Docker + WebUSB)

**English** · [Polski](README.pl.md)

Watch a drone's **analog FPV video** on a Mac, in the browser, with a cheap USB Wi-Fi adapter used as a radio
receiver. Nicknamed the **"hacked FPV stream"**: you see the drone's camera picture without its goggles.

This project takes [fpvDROID](https://github.com/Auburn/fpvDROID), an Android receiver for analog and HDZero FPV
video, and:

- runs its receiver as a **web app on macOS**, built and served with **Docker**;
- adds an **ELRS 2.4 GHz monitor** (experimental) that finds ExpressLRS radio-control links on the same adapter;
- tells owners of the **ALFA AWUS036ACH** why that adapter cannot work.

> **Is it hacking?** Not really. Analog FPV video (and HDZero) is broadcast **without encryption**: any receiver
> tuned to the channel shows the picture, which is exactly how spectator goggles at a race work. Nothing is
> cracked or bypassed. The clever part is turning a Wi-Fi chip into a receiver that can pick up a video signal.
> See [the legal note](#legal-note).

---

## Contents

1. [What you need](#what-you-need)
2. [Quick start](#quick-start)
3. [How the "hacked FPV stream" works](#how-the-hacked-fpv-stream-works)
4. [ELRS 2.4 GHz monitor (experimental)](#elrs-24-ghz-monitor-experimental)
5. [The Android app](#the-android-app)
6. [Project layout and building](#project-layout-and-building)
7. [Legal note](#legal-note)
8. [Credits and license](#credits-and-license)

---

## What you need

- A Mac (Apple Silicon or Intel) with **Docker Desktop**, and **Chrome or Edge**. Safari and Firefox have no WebUSB.
- A USB Wi-Fi adapter with the **Realtek RTL8812BU** chip, in a **USB 3** port:

| Adapter | USB ID | Status |
|---|---|---|
| TP-Link Archer **T3U Plus** (AC1300) | `2357:0138` | **Works** (video tested on an Apple Silicon Mac with this project) |
| TP-Link Archer T4U v3 | `2357:0115` | Works (fpvDROID's tests) |
| TP-Link Archer T3U | `2357:012d` | Should work (same chip) |
| Generic RTL8812BU (e.g. Comfast CF-812AC) | `0bda:b812` | Works (fpvDROID's development adapter) |
| **ALFA AWUS036ACH** | `0bda:8812` | **Cannot work** (see below) |

### Why the ALFA AWUS036ACH cannot work

The AWUS036ACH has the **RTL8812AU** chip (Realtek "Jaguar1"). The names are close, but the app needs the
**RTL8812BU** (Jaguar2). It reads raw radio samples from a logic-analyser block that only the newer chips have, and
the 8812AU has no such block. Its on-chip CPU is also a different kind. No software can add the missing hardware.
If you pick an AWUS036ACH in the browser, the page explains this.

---

## Quick start

```sh
git clone https://github.com/pjsig30/fpvdroid-macos-docker.git
cd fpvdroid-macos-docker
./start-macos.sh        # = docker compose up -d --build, then opens http://localhost:8080 in Chrome
```

1. The **first build takes 10–30 minutes**: it compiles the C++ receiver to WebAssembly, under x86 emulation on
   Apple Silicon. Later starts take seconds.
2. Plug in the adapter and click **Connect**. Pick "802.11ac NIC" and allow access.
3. If the page says the adapter restarted in USB 3 mode, click **Connect** and pick it again.
4. It **scans** 5.36–5.95 GHz and shows the strongest analog video. The ⚙ button rescans and lists every channel
   it found. **F** toggles full screen.

Stop it with `docker compose down`.

Notes:

- Open it as **`http://localhost:8080`**. WebUSB only works in a secure context, and `localhost` counts as one.
  The port is bound to `127.0.0.1`, so the server is not reachable from your network.
- The browser version receives at **20 MS/s** (the most WebUSB carries), which is enough for **analog video**.
  HDZero needs 40 MS/s, which only the Android app reaches.
- macOS needs no driver: the browser takes the adapter directly.

---

## How the "hacked FPV stream" works

### 1. What the drone sends

An analog FPV drone's video transmitter (VTX) takes the camera's **composite video** (NTSC or PAL) and
**frequency-modulates** it onto a 5.8 GHz carrier. The channels are standardised (bands A, B, E, F, R (Raceband)
and L (Lowband)), and there is no encryption or pairing. That is why any pair of goggles on the same channel shows
the same picture.

### 2. Turning a Wi-Fi chip into a radio receiver

A Wi-Fi adapter normally only hands the computer finished Wi-Fi packets. fpvDROID uses two open-source projects to
make the RTL8812BU hand over **raw radio samples (I/Q)** instead:

```
 drone VTX ──5.8 GHz FM──► antenna ─► RTL8812BU
                                       │  RF front end + ADC (12-bit I/Q)
                                       │  logic-analyser tap ──► ring buffer in the chip's TX FIFO
                                       │  small MIPS program on the chip's CPU ships each 64 KiB bank
                                       ▼
                                   USB bulk transfers ─► computer: up to 40 million samples/s
```

- **[devourer](https://github.com/OpenIPC/devourer)** is a userspace driver. It brings the chip up (firmware, RF
  setup, tuning) without the operating system's Wi-Fi driver.
- **[wifi-sdr](https://github.com/snokvist/wifi-sdr)** uses a debug feature of the chip, a **logic analyser** that can
  record the ADC's samples into on-chip memory. It loads a tiny program onto the chip's embedded MIPS CPU (in RAM
  only, nothing is flashed) that streams that memory to the computer, bank after bank.

The result is a cheap **software-defined radio**: about 18 MHz (at 20 MS/s) or 36 MHz (at 40 MS/s) of spectrum
around any frequency the chip can tune.

### 3. From samples back to a picture

fpvDROID's decoder (C++, `native/dsp` in fpvDROID) does in software what an analog receiver does in hardware:

1. **Scan**: sweep the FPV bands and find "pilots", humps of energy that pass a check for video sync pulses.
2. **Tune** to the chosen channel (the hardware centre is kept off the channel, so the chip's DC filter doesn't
   eat the picture).
3. **FM-demodulate**: the change of phase between samples gives back the composite video signal.
4. **Sync**: find the horizontal (line) and vertical (field) sync pulses, which tell where each line and picture starts.
5. **Colour**: lock to the colour burst (NTSC or PAL), separate brightness from colour with a comb filter, and
   convert to RGB.
6. **Deinterlace** and draw it, line by line, as it is decoded (low latency).

In this project that whole chain is the same C++, **compiled to WebAssembly**. libusb's Emscripten backend
talks to the adapter through Chrome's **WebUSB**, and Docker only builds the app and serves the web page:

```
 Docker (build + serve)                  Chrome / Edge on the Mac
 ┌──────────────────────────┐  http://   ┌───────────────────────────────────────────┐   WebUSB   ┌──────────────┐
 │ emsdk: C++ → .wasm       │ localhost  │ app.js (UI) + worker.js                   │ ─────────► │ RTL8812BU    │
 │ node: serve.mjs + COOP/  │ ─────────► │ fpvdroid.wasm: decoder, radio, wifi-sdr,  │            │ USB adapter  │
 │       COEP headers       │   :8080    │ devourer, libusb (WebUSB backend)         │            └──────────────┘
 └──────────────────────────┘            └───────────────────────────────────────────┘
```

The container never touches USB: Docker Desktop on macOS cannot pass USB devices into a container, so the browser
reaches the adapter instead.

### 4. What it can and cannot show

| System | Encrypted? | Here |
|---|---|---|
| Analog FPV (NTSC / PAL) | No | **Video, in colour** (web and Android) |
| HDZero | No (its own digital format) | Video on the **Android app** only (needs 40 MS/s) |
| DJI (O3, O4, V1/V2), Walksnail Avatar | **Yes** | Seen as signals on the spectrum, **cannot be decoded** |

---

## ELRS 2.4 GHz monitor (experimental)

ExpressLRS (ELRS) is a common radio-control link between a pilot's handset and the drone. This monitor tunes the
same adapter to 2.4 GHz and tries to **detect** an ELRS link and describe it. It does **not** decode or control
anything.

Click **ELRS 2.4 GHz** on the start card (or **ELRS 2.4** while watching video). **Back to video** returns to the
receiver.

- **Spectrum and waterfall** of 2398–2486 MHz, with Wi-Fi channels 1, 6 and 11 marked. **Watch** listens to one
  ~18 MHz window. **Sweep band** steps through the band in four windows.
- **Link card**: packet rate (50 / 150 / 250 / 333 / 500 Hz, F500 / F1000), modulation (LoRa with spreading factor
  and bandwidth, or FLRC), airtime, packets heard per second, channels heard, signal over the noise floor, and a
  second power level when it hears both the handset and the receiver's telemetry.
- **Auto gain** (on by default) turns the gain down while a nearby handset overloads the adapter.
- **Capture 0.5 s** downloads raw I/Q (`.cs16`, int16 I,Q, plus a `.json`) for offline analysis.

How it detects a link (`elrs/elrs_detect.h`):

1. Short FFTs (12.8 µs) find narrow bursts of energy and follow each one for its length.
2. A **LoRa** packet's frequency climbs steadily and wraps once per symbol (a "chirp"). The slope and the symbol
   time give its bandwidth and **spreading factor**.
3. ELRS **hops** between ~80 channels but sends on a **fixed time grid**. The start times of the packets the window
   hears line up on the packet period. Bluetooth and Wi-Fi don't, so this separates them.

**Current status: detection is intermittent.** In simulation it recognises every ELRS 2.4 GHz mode (30 test
cases, including a weak link and a handset 60 dB over the noise). On the first real test with a T3U Plus it showed
the link only for moments, and I'm still working on why. Known limits:

- One 20 MS/s window covers about a **quarter** of ELRS's 80 MHz, so it hears roughly 1 packet in 4. It can
  recognise a link but cannot follow every packet. Following every packet needs a receiver that covers the whole
  band.
- **Packet contents are not decoded** (sticks, switches, telemetry). That would need LoRa/FLRC demodulation plus
  the link's **binding phrase** to follow its hop sequence. The capture button exists to develop that against your
  own link.
- Levels are relative: the chip has no calibrated power reading.
- 900 MHz ELRS is out of reach: the adapter covers 2.4 and 5 GHz only.

When reporting a problem, include the grey status lines from the ELRS screen (DSP %, dropped, restarts, gain) and,
if you can, a capture taken while the transmitter is on.

---

## The Android app

The original fpvDROID runs on Android 10+ phones with USB 3 (Pixel 6 and newer work well). It does analog video
and **HDZero** at 40 MS/s, but not the ELRS monitor. Install the official release:

```sh
brew install --cask android-platform-tools       # adb
# on the phone: Settings → About phone → tap Build number 7×, then Developer options → USB debugging
adb install -r fpvdroid.apk                        # from github.com/Auburn/fpvDROID/releases/latest
```

Plug the adapter into the phone with a USB 3 OTG adapter, open fpvDROID, and allow it to use the adapter.

---

## Project layout and building

| Path | What it is |
|---|---|
| `Dockerfile` | Stage 1: Emscripten 4.0.12 (the version fpvDROID pins). Checks out fpvDROID at a fixed commit with its submodules, applies `patches/`, adds `elrs/` and `web-overlay/`, and runs fpvDROID's `scripts/build-web.sh`. Stage 2: Node 22 Alpine serving the site. |
| `docker/serve.mjs` | Static server with the COOP/COEP headers that WebAssembly threads need, plus `/healthz`. |
| `docker-compose.yml`, `start-macos.sh` | One service on `127.0.0.1:8080`; a launcher that builds, starts and opens Chrome. |
| `patches/web-0001-rtl8812au-notice.patch` | Explains to RTL8812AU users (AWUS036ACH) why their adapter cannot work. |
| `patches/web-0002-elrs-monitor.patch` | Wires the ELRS monitor into fpvDROID's web build: commands, 10 Hz updates, capture relay, screen markup, `app.js` hooks. |
| `elrs/elrs_detect.*` | The ELRS detector (pure DSP, no hardware). |
| `elrs/elrs_monitor.*` | The 2.4 GHz monitor around wifi-sdr's `Receiver`: sweep, watch, auto gain, capture. |
| `elrs/tests/elrs_sim_test.cpp` | Simulation test: hopping ELRS (LoRa SF5–SF8, FLRC), Bluetooth, Wi-Fi, noise. |
| `web-overlay/site/elrs.js`, `elrs.css` | The ELRS screen. |

Build a different fpvDROID commit: `docker compose build --build-arg FPVDROID_REF=<commit>` (the patches may then
need updating). Run the ELRS tests on the Mac, without hardware:

```sh
c++ -std=c++20 -O2 -Ielrs elrs/tests/elrs_sim_test.cpp elrs/elrs_detect.cpp -o /tmp/elrs_sim_test && /tmp/elrs_sim_test
```

---

## Legal note

- Receiving analog FPV is what spectators, race organisers and pilots' friends do every day, and fpvDROID was made
  for exactly that. Watch **your own** drones, or others' **with their consent** (e.g. at an event).
- Recording, sharing or using someone else's transmission without consent may be illegal. In Poland, for example,
  art. 267 § 3 of the Criminal Code covers using a device to obtain information not intended for you, and radio
  communications are protected by communications secrecy. Other countries have similar rules.
- This project is **receive-only**: the chip cannot transmit arbitrary signals, and nothing here jams, takes over
  or interferes with a drone or its control link.

---

## Credits and license

- [fpvDROID](https://github.com/Auburn/fpvDROID) (Auburn): the receiver, decoder and web version this builds on.
- [kepyur](https://github.com/gilankpam/kepyur): the app fpvDROID forked from, and its HDZero decoder.
- [wifi-sdr](https://github.com/snokvist/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer): raw I/Q
  from Realtek adapters.
- [Play RX](https://github.com/scerstt/PlayRX), [FPVDesktopWiFiReceiver](https://github.com/Pwn3dP4nd4/FPVDesktopWiFiReceiver):
  ideas and parts used by fpvDROID.
- [ExpressLRS](https://github.com/ExpressLRS/ExpressLRS): the radio-control link the ELRS monitor looks for (not
  affiliated).

License: **GPL-2.0**, as fpvDROID and wifi-sdr (GPL-2.0-only).
