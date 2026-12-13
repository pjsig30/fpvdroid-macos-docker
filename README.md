# fpvDROID web on macOS, with Docker

This runs [fpvDROID](https://github.com/Auburn/fpvDROID)'s analog FPV receiver as a web app on a Mac. Docker builds
it and serves it. The app itself runs in Chrome or Edge, which reaches the USB Wi-Fi adapter over WebUSB.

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
- To build a different fpvDROID commit: `docker compose build --build-arg FPVDROID_REF=<commit>`. The notice patch
  may then need updating.

## Files

| File | What it does |
|---|---|
| `Dockerfile` | Stage 1: Emscripten 4.0.12 (the version fpvDROID pins), checks out fpvDROID at a fixed commit with its submodules, applies `patches/`, runs fpvDROID's own `scripts/build-web.sh`. Stage 2: Node 22 Alpine serving the site. |
| `docker/serve.mjs` | Static server with the COOP/COEP headers that WebAssembly threads need, plus `/healthz`. |
| `docker-compose.yml` | One service on `127.0.0.1:8080`. |
| `start-macos.sh` | Builds and starts the container, waits for it, opens Chrome/Edge. |
| `patches/web-0001-rtl8812au-notice.patch` | Tells RTL8812AU users (such as AWUS036ACH owners) why their adapter cannot work. |

License: fpvDROID is GPL-2.0, and so is anything built from it here.
