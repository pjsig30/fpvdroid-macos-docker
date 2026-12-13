// ELRS 2.4 GHz detector: finds ExpressLRS links in raw IQ from the RTL8812BU (wifi-sdr), and draws the
// 2.4 GHz spectrum and waterfall.
//
// How it works (no hardware here; elrs_monitor.h feeds it):
//   1. Each block of samples is cut into 256-point FFT frames (12.8 us at 20 MS/s). The noise floor is the
//      median bin power of each bank.
//   2. In each frame, runs of bins more than thresh_db over the floor are joined frame to frame into bursts
//      (one packet on the air), followed while they move inside their own span (a LoRa chirp sweeps its whole
//      bandwidth every symbol).
//   3. A finished burst is measured: length, width, centre, power, and whether its centre climbs steadily from
//      frame to frame (a LoRa up-chirp). The slope of that climb is BW^2 / 2^SF, which gives the spreading factor.
//   4. The bursts of the last few seconds are tested against the ELRS packet periods (1, 2, 3, 4, 6.67, 10,
//      20 ms): an ELRS link sends on a fixed grid in time while it hops in frequency, so the start times of its
//      packets line up on that period whichever channels the window happens to see. The longest period they
//      line up on is the packet rate. Two clusters of power are the handset's packets and the receiver's
//      telemetry.
// Everything is relative to the adapter's noise floor: the chip has no calibrated power reading.
#pragma once
#include <complex>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace elrs {

using cf = std::complex<float>;

struct Burst {
  uint32_t gen = 0;      // the stream run it came from (times are comparable only within one)
  double t_s = 0;        // start, from the start of its run
  double dur_s = 0;
  double f_mhz = 0;      // centre of the span it covered
  double bw_mhz = 0;     // span covered over the whole burst
  float snr_db = 0;      // peak bin power over the noise floor
  float mean_db = 0;     // mean of the per-frame peak powers over the floor
  double slope_hz_s = 0; // chirp slope (0: not a chirp)
  double tsym_s = 0;     // chirp symbol time: the commonest gap between wraps (the preamble's)
  bool chirp = false;
  bool clipped = false;  // the ADC was at full scale during it
};

struct Settings {
  double span_lo_mhz = 2398, span_hi_mhz = 2486, bin_mhz = 0.25;  // the display grid
  float thresh_db = 8;     // a bin is "on" this far over the floor
  double keep_s = 6;       // bursts kept for the link analysis (50 Hz: ~1 in 4 of 300 packets seen)
  double row_s = 0.05;     // one waterfall row per this much signal
};

class Detector {
public:
  static constexpr int kFft = 256;
  explicit Detector(Settings s = {});

  // n samples (a multiple of kFft is used; the rest is dropped) that start at sample index sample0 of stream run
  // gen, captured at fs around centre_hz. now_s: a steady clock, for ageing. peak: the largest |I| or |Q| in raw
  // ADC units (2047 = full scale), for the clip flag.
  void process(const cf *x, size_t n, double fs, double centre_hz, uint32_t gen, uint64_t sample0, double now_s,
               int peak = 0);
  // The whole picture for the page, and the waterfall rows made since the last call. Any thread.
  std::string json(double now_s);
  void reset();

  // For tests: the finished bursts kept now, and the analysis on its own.
  std::vector<Burst> bursts() const;
  struct Link {
    bool found = false;
    bool chirp = false;
    double period_ms = 0, coherence = 0, confidence = 0;
    int sf = 0;
    double bw_mhz = 0, dur_ms = 0, seen_per_s = 0;
    int n = 0, channels = 0;
    double spacing_mhz = 0;
    // power over the floor of the main cluster of packets, and of a second one at least 5 dB apart (other_share
    // 0: one cluster): the two ends of the link, handset and receiver telemetry
    float main_db = 0, other_db = 0;
    double other_share = 0;
    std::string mode;                   // e.g. "500 Hz (LoRa SF5)"
  };
  // prefer_period_ms: the period of a link already found; it is kept on weaker evidence (hysteresis)
  Link analyse(double now_s, double prefer_period_ms = 0) const;

private:
  struct Active {
    int64_t first_f = 0, last_f = 0;
    int lo = 0, hi = 0;
    float peak = 0;
    double sum_peak_db = 0;
    int frames = 0;
    std::vector<std::pair<int64_t, float>> centroids;  // (frame, centroid bin)
    std::vector<uint16_t> hits;  // per FFT bin: the frames it was lit in (the span ignores stray noise bins)
    bool clipped = false;
  };
  void fft(cf *a) const;
  void finish(Active &a, double fs, double centre_hz);
  void end_all();
  void add_row(const std::vector<float> &row_db);

  Settings _s;
  std::vector<cf> _tw;
  std::vector<int> _rev;
  std::vector<float> _win;

  mutable std::mutex _m;  // everything below
  uint32_t _gen = UINT32_MAX;
  double _fs = 0, _centre = 0;
  int64_t _next_f = -1;    // the frame expected next in this run (a gap ends every burst)
  float _floor = 0;        // linear power
  std::vector<Active> _active;
  std::deque<Burst> _done;
  double _now = 0;
  uint64_t _bursts_total = 0, _wide_total = 0;
  int _clip_peak = 0;
  double _clip_at = -10;
  // display
  int _nbins = 0;
  std::vector<float> _avg_db, _peak_db;   // per display bin, over the floor; -1: never seen
  std::vector<double> _seen_at;
  std::vector<float> _row_max;            // the waterfall row being built
  int64_t _row_frames = 0;
  std::deque<std::vector<int8_t>> _rows;  // finished rows, -1: no data
  // the last link found, shown for kHoldS after the analysis last found it (it flickers near its thresholds)
  Link _held;
  double _held_at = -1;
};

}  // namespace elrs
