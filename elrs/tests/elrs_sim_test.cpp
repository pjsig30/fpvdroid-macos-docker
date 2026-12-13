// Synthetic test of the ELRS detector: a 20 MS/s window at 2442 MHz with a hopping ELRS link (LoRa chirps or
// FLRC-like bursts on a fixed packet grid, telemetry weaker), Bluetooth-like GFSK bursts, Wi-Fi bursts and noise.
//   c++ -std=c++20 -O2 -I.. elrs_sim_test.cpp ../elrs_detect.cpp -o elrs_sim_test && ./elrs_sim_test [--time]
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "elrs_detect.h"

using elrs::cf;
constexpr double kPi = 3.14159265358979323846;
constexpr double kFs = 20e6, kCentre = 2442e6;
constexpr size_t kBank = 8192;

struct Scene {
  bool elrs = true;
  bool lora = true;
  int sf = 6;
  double period_ms = 4;
  double snr_db = 20;
  bool ble = true, wifi = true;
  double seconds = 3;
};

// add a burst whose instantaneous frequency (Hz, relative to kCentre) is f(t) for t in [0, dur)
template <class F>
void add_burst(std::vector<cf> &x, double t0, double dur, double amp, F f) {
  const size_t a = static_cast<size_t>(t0 * kFs), n = static_cast<size_t>(dur * kFs);
  double ph = 0;
  for (size_t i = 0; i < n && a + i < x.size(); i++) {
    const double t = i / kFs;
    ph += 2 * kPi * f(t) / kFs;
    x[a + i] += cf(static_cast<float>(amp * std::cos(ph)), static_cast<float>(amp * std::sin(ph)));
  }
}

std::vector<cf> make(const Scene &s, std::mt19937 &rng) {
  const size_t n = static_cast<size_t>(s.seconds * kFs) / kBank * kBank;
  std::vector<cf> x(n);
  std::normal_distribution<float> g(0, 1 / std::sqrt(2.0f));
  for (auto &v : x) v = cf(g(rng), g(rng));
  std::uniform_real_distribution<double> u(0, 1);
  // noise power per sample is 1; a signal of amplitude A over a FFT bin's bandwidth: the detector works per bin,
  // so set the amplitude for the wanted SNR over the bins the signal covers (~0.8 MHz of 20)
  if (s.elrs) {
    const double amp = std::sqrt(std::pow(10, s.snr_db / 10) * (s.lora ? 0.8 : 1.3) / 20.0);
    const double B = 812.5e3;
    const double Ts = std::pow(2, s.sf) / B;
    std::vector<int> hop(80);
    for (int i = 0; i < 80; i++) hop[i] = i;
    std::shuffle(hop.begin(), hop.end(), rng);
    int k = 0;
    const double offset = 0.37e-3;
    for (double t = offset; t < s.seconds - 0.01; t += s.period_ms * 1e-3, k++) {
      const double ch = 2400.4e6 + hop[(k / 4) % 80] * 1e6 - kCentre;  // a hop every 4 packets
      const bool telem = k % 8 == 7;
      const double a = telem ? amp * std::pow(10, -12 / 20.0) : amp;
      const double jitter = (u(rng) - 0.5) * 4e-6;
      if (s.lora) {
        const int pre = 12, payload = 20;
        std::vector<int> sym(payload);
        for (auto &v : sym) v = static_cast<int>(u(rng) * std::pow(2, s.sf));
        const double dur = (pre + 2.25 + payload) * Ts;
        const int N = 1 << s.sf;
        add_burst(x, t + jitter, dur, a, [&](double tt) {
          const double i = tt / Ts;
          if (i < pre) return ch - B / 2 + B * std::fmod(tt, Ts) / Ts;                       // up-chirps
          if (i < pre + 2.25) return ch + B / 2 - B * std::fmod(tt - pre * Ts, Ts) / Ts;    // the sync down-chirps
          const double tp = tt - (pre + 2.25) * Ts;
          const int si = std::min(payload - 1, static_cast<int>(tp / Ts));
          const double frac = std::fmod(tp, Ts) / Ts + static_cast<double>(sym[si]) / N;
          return ch - B / 2 + B * std::fmod(frac, 1.0);                                      // data symbols
        });
      } else {  // FLRC-like: 1.3 Mb/s 2-FSK, 120 us
        std::vector<int> bits(200);
        for (auto &b : bits) b = u(rng) < 0.5;
        add_burst(x, t + jitter, 120e-6, a, [&](double tt) {
          return ch + (bits[static_cast<size_t>(tt * 1.3e6) % bits.size()] ? 325e3 : -325e3);
        });
      }
    }
  }
  if (s.ble) {  // ~300 packets/s across the band, 1 Mb/s GFSK on the 2 MHz grid, at random times
    const double amp = std::sqrt(std::pow(10, 22 / 10.0) * 1.0 / 20.0);
    for (double t = 0; t < s.seconds - 0.01; t += -std::log(1 - u(rng)) / 300.0) {
      const double ch = 2402e6 + 2e6 * static_cast<int>(u(rng) * 40) - kCentre;
      const double dur = 80e-6 + u(rng) * 300e-6;
      std::vector<int> bits(400);
      for (auto &b : bits) b = u(rng) < 0.5;
      add_burst(x, t, dur, amp, [&](double tt) { return ch + (bits[static_cast<size_t>(tt * 1e6) % 400] ? 250e3 : -250e3); });
    }
  }
  if (s.wifi) {  // channel 6: 16.6 MHz of OFDM-like noise, 60 bursts/s
    std::normal_distribution<float> w(0, 1);
    for (double t = 0; t < s.seconds - 0.01; t += -std::log(1 - u(rng)) / 60.0) {
      const size_t a = static_cast<size_t>(t * kFs), len = static_cast<size_t>((100e-6 + u(rng) * 1.5e-3) * kFs);
      // band-limited noise: sum of 52 tones
      std::vector<double> ph(52);
      for (auto &p : ph) p = u(rng) * 2 * kPi;
      for (size_t i = 0; i < len && a + i < x.size(); i++) {
        if (i % 80 == 0)
          for (auto &p : ph) p = u(rng) * 2 * kPi;  // a new OFDM symbol every 4 us
        cf v = 0;
        for (int k = 0; k < 52; k++) {
          const double f = (2437e6 - kCentre) + (k - 26) * 312.5e3;
          v += std::polar(0.6f, static_cast<float>(2 * kPi * f * i / kFs + ph[k]));
        }
        x[a + i] += v;
      }
    }
  }
  return x;
}

struct Result {
  elrs::Detector::Link link;
  double us_per_bank;
};

Result run(const Scene &s, unsigned seed) {
  std::mt19937 rng(seed);
  const auto x = make(s, rng);
  elrs::Detector d;
  const auto t0 = std::chrono::steady_clock::now();
  for (size_t b = 0; b + kBank <= x.size(); b += kBank)
    d.process(&x[b], kBank, kFs, kCentre, 7, b, b / kFs, 100);
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  const std::string j = d.json(s.seconds);
  if (std::getenv("ELRS_JSON")) std::printf("%s\n", j.c_str());
  return {d.analyse(s.seconds), us / (x.size() / kBank)};
}

int main(int argc, char **argv) {
  const bool timing = argc > 1 && !std::strcmp(argv[1], "--time");
  int fails = 0;
  struct Case {
    const char *name;
    Scene s;
    bool found;
    double period;
    int sf;
    bool chirp;
  };
  const Case cases[] = {
      {"500 Hz LoRa SF5", {true, true, 5, 2.0}, true, 2.0, 5, true},
      {"250 Hz LoRa SF6", {true, true, 6, 4.0}, true, 4.0, 6, true},
      {"150 Hz LoRa SF7", {true, true, 7, 20.0 / 3}, true, 20.0 / 3, 7, true},
      {"50 Hz LoRa SF8", {true, true, 8, 20.0, 20, true, true, 6}, true, 20.0, 8, true},
      {"250 Hz LoRa SF6, weak (10 dB)", {true, true, 6, 4.0, 10}, true, 4.0, 6, true},
      {"500 Hz LoRa SF5, handset close (60 dB)", {true, true, 5, 2.0, 60}, true, 2.0, 5, true},
      {"F1000 (FLRC)", {true, false, 0, 1.0}, true, 1.0, 0, false},
      {"F500 (FLRC)", {true, false, 0, 2.0}, true, 2.0, 0, false},
      {"no ELRS: Bluetooth + Wi-Fi only", {false}, false, 0, 0, false},
      {"no ELRS: noise only", {false, true, 6, 4, 20, false, false}, false, 0, 0, false},
  };
  double worst_us = 0;
  for (const Case &c : cases) {
    for (unsigned seed = 1; seed <= 3; seed++) {
      const Result r = run(c.s, seed);
      const auto &L = r.link;
      worst_us = std::max(worst_us, r.us_per_bank);
      bool ok = L.found == c.found;
      if (ok && c.found) {
        ok = std::fabs(L.period_ms - c.period) < 0.02 * c.period && L.chirp == c.chirp && (!c.chirp || L.sf == c.sf);
      }
      std::printf("%s %-40s seed %u: found %d mode \"%s\" period %.3f ms sf %d bw %.2f MHz dur %.3f ms "
                  "coh %.2f conf %.2f n %d ch %d spacing %.2f power main %.1f other %.1f dB (%.0f%%)\n",
                  ok ? "PASS" : "FAIL", c.name, seed, L.found, L.mode.c_str(), L.period_ms, L.sf, L.bw_mhz,
                  L.dur_ms, L.coherence, L.confidence, L.n, L.channels, L.spacing_mhz, L.main_db, L.other_db,
                  100 * L.other_share);
      fails += !ok;
    }
  }
  const double bank_us = kBank / kFs * 1e6;
  std::printf("processing: worst %.0f us per bank (a bank lasts %.0f us at 20 MS/s: %.0f%% of one core)\n", worst_us,
              bank_us, 100 * worst_us / bank_us);
  (void)timing;
  std::printf(fails ? "%d FAILED\n" : "all passed\n", fails);
  return fails ? 1 : 0;
}
