# fpvDROID web for macOS, built and served with Docker.
#
# Stage 1 compiles fpvDROID's own web target (decoder + radio + wifi-sdr + devourer + libusb) to WebAssembly with
# Emscripten. Stage 2 is a small Node server for the result.
#
# The container never touches the USB adapter: Docker Desktop on macOS cannot pass USB devices to a container.
# The page runs in Chrome/Edge on the Mac and reaches the adapter itself over WebUSB.

# The same Emscripten version fpvDROID pins in shell.nix (JSPI, wasm exceptions, pthreads).
ARG EMSDK_VERSION=4.0.12

# emscripten/emsdk is published for amd64 only. Its output is WebAssembly, the same whatever CPU built it, so on
# Apple Silicon this stage runs under Docker Desktop's x86 emulation (Rosetta) and the server stage runs natively.
FROM --platform=linux/amd64 emscripten/emsdk:${EMSDK_VERSION} AS build

# cmake/ninja/pkg-config for the build; mipsel binutils + xxd assemble wifi-sdr's on-chip streamer (MIPS16e2);
# git for the checkout and for the patch step in native/cmake/patches.cmake.
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      git ca-certificates cmake ninja-build pkg-config xxd binutils-mipsel-linux-gnu \
 && rm -rf /var/lib/apt/lists/*

ARG FPVDROID_REPO=https://github.com/Auburn/fpvDROID.git
# The commit this setup was written and checked against. Override with --build-arg to try another.
ARG FPVDROID_REF=18262ec22c3dd9fd15b1b78a9587463d854a707f

WORKDIR /src
RUN git init fpvDROID \
 && cd fpvDROID \
 && git remote add origin "${FPVDROID_REPO}" \
 && git fetch --depth 1 origin "${FPVDROID_REF}" \
 && git checkout --quiet FETCH_HEAD \
 && git submodule update --init --depth 1 third_party/libusb third_party/wifi-sdr \
 && git -C third_party/wifi-sdr submodule update --init --depth 1 external/devourer

WORKDIR /src/fpvDROID
COPY patches/ /src/overlay-patches/
RUN for p in /src/overlay-patches/*.patch; do echo "applying $p"; git apply -p1 "$p"; done
# The ELRS 2.4 GHz monitor: its C++ (built into fpvdroid.wasm by web-0002's CMake change) and its page files.
COPY elrs/elrs_detect.h elrs/elrs_detect.cpp elrs/elrs_monitor.h elrs/elrs_monitor.cpp /src/fpvDROID/elrs/
COPY web-overlay/site/ /src/fpvDROID/web/site/

# build-web.sh finds mipsel-linux-gnu-{as,ld,objcopy} by itself. devourer finds the WebUSB libusb that the first
# step builds with pkg-config. Emscripten 4.0.12's toolchain file no longer copies EM_PKG_CONFIG_PATH into
# PKG_CONFIG_PATH (it only sets PKG_CONFIG_LIBDIR), so PKG_CONFIG_PATH is set here directly.
ENV EM_PKG_CONFIG_PATH=/src/fpvDROID/build/web/prefix/lib/pkgconfig \
    PKG_CONFIG_PATH=/src/fpvDROID/build/web/prefix/lib/pkgconfig
RUN bash scripts/build-web.sh

FROM node:22-alpine AS runtime
ENV NODE_ENV=production HOST=0.0.0.0 PORT=8080 SITE_DIR=/srv/site
COPY --from=build /src/fpvDROID/build/web/site /srv/site
COPY docker/serve.mjs /srv/serve.mjs
USER node
EXPOSE 8080
HEALTHCHECK --interval=30s --timeout=3s CMD wget -qO- http://127.0.0.1:8080/healthz || exit 1
CMD ["node", "/srv/serve.mjs"]
