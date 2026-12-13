// ELRS 2.4 GHz detector (elrs_detect.h has the method).
#include "elrs_detect.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace elrs {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMaxBurstS = 14e-3;  // longer than any ELRS packet (50 Hz SF8: ~11 ms): ended there
constexpr double kWideMhz = 4.0;       // wider than this is not a narrowband packet (Wi-Fi)
constexpr float kTrim = 158.49f;       // 10^(22/10): a run is cut where it falls 22 dB below its peak
// For exponential (chi-square, 2 dof) noise power, the 25th percentile is 0.2877 of the mean.
constexpr float kP25ToMean = 1.0f / 0.28768f;

float db(float lin) { return 10.0f * std::log10(std::max(lin, 1e-12f)); }

std::string num(double v, int digits = 2) {
  if (!std::isfinite(v)) return "0";
  char b[48];
  std::snprintf(b, sizeof b, "%.*f", digits, v);
  return b;
}

// ELRS 2.4 GHz packet periods: 1 ms (F1000, FLRC), 2 (500 Hz, F500, D500), 3 (333 Hz Full), 4 (250 Hz, D250),
// 6.67 (150 Hz), 10 (100 Hz Full), 20 (50 Hz). Tried longest first (see analyse()).
const double kChirpPeriods[] = {20.0, 10.0, 20.0 / 3.0, 4.0, 3.0, 2.0};  // (ELRS has no 1000 Hz LoRa mode)
const double kFlrcPeriods[] = {4.0, 2.0, 1.0};

std::string chirp_mode(double period_ms, int sf) {
  const char *rate = "?";
  if (std::fabs(period_ms - 2) < 0.1) rate = "500 Hz";
  else if (std::fabs(period_ms - 4) < 0.1) rate = "250 Hz";
  else if (std::fabs(period_ms - 20.0 / 3.0) < 0.1) rate = "150 Hz";
  else if (std::fabs(period_ms - 20) < 0.3) rate = "50 Hz";
  else if (std::fabs(period_ms - 3) < 0.1) rate = "333 Hz Full";
  else if (std::fabs(period_ms - 10) < 0.2) rate = "100 Hz Full";
  return std::string(rate) + " (LoRa" + (sf ? " SF" + std::to_string(sf) : std::string()) + ")";
}

std::string flrc_mode(double period_ms) {
  if (std::fabs(period_ms - 1) < 0.05) return "F1000 (FLRC)";
  if (std::fabs(period_ms - 2) < 0.1) return "F500 or D500 (FLRC)";
  if (std::fabs(period_ms - 4) < 0.1) return "D250 (FLRC)";
  return "FLRC";
}

}  // namespace

Detector::Detector(Settings s) : _s(s) {
  _tw.resize(kFft / 2);
  for (int k = 0; k < kFft / 2; k++) _tw[k] = std::polar(1.0f, static_cast<float>(-2 * kPi * k / kFft));
  _rev.resize(kFft);
  int bits = 0;
  while ((1 << bits) < kFft) bits++;
  for (int i = 0; i < kFft; i++) {
    int r = 0;
    for (int b = 0; b < bits; b++) r |= ((i >> b) & 1) << (bits - 1 - b);
    _rev[i] = r;
  }
  _win.resize(kFft);
  for (int i = 0; i < kFft; i++) _win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / kFft));
  _nbins = static_cast<int>(std::lround((_s.span_hi_mhz - _s.span_lo_mhz) / _s.bin_mhz));
  reset();
}

void Detector::reset() {
  std::lock_guard<std::mutex> l(_m);
  _gen = UINT32_MAX;
  _fs = _centre = 0;
  _next_f = -1;
  _floor = 0;
  _active.clear();
  _done.clear();
  _bursts_total = _wide_total = 0;
  _clip_peak = 0;
  _avg_db.assign(_nbins, -1);
  _peak_db.assign(_nbins, -1);
  _seen_at.assign(_nbins, 0);
  _row_max.assign(_nbins, -1);
  _row_frames = 0;
  _rows.clear();
  _held = Link{};
  _held_at = -1;
}

void Detector::fft(cf *a) const {
  for (int i = 0; i < kFft; i++)
    if (i < _rev[i]) std::swap(a[i], a[_rev[i]]);
  for (int len = 2; len <= kFft; len <<= 1) {
    const int half = len >> 1, step = kFft / len;
    for (int i = 0; i < kFft; i += len)
      for (int j = 0; j < half; j++) {
        const cf t = a[i + j + half] * _tw[j * step];
        a[i + j + half] = a[i + j] - t;
        a[i + j] += t;
      }
  }
}

void Detector::process(const cf *x, size_t n, double fs, double centre_hz, uint32_t gen, uint64_t sample0,
                       double now_s, int peak) {
  const size_t frames = n / kFft;
  if (!frames || fs <= 0) return;
  std::lock_guard<std::mutex> l(_m);
  _now = now_s;
  if (gen != _gen || fs != _fs || centre_hz != _centre) {
    end_all();
    _gen = gen;
    _fs = fs;
    _centre = centre_hz;
    _next_f = -1;
    _floor = 0;
  }
  if (peak >= 2040) _clip_at = now_s;  // the ADC at full scale: the gain is too high for what is on the air
  _clip_peak = (now_s - _clip_at) < 1.0 ? 1 : 0;

  const double bin_hz = fs / kFft;
  const double half = fs >= 39e6 ? 17e6 : 0.46 * fs;  // the chip's RX filter: BW40 DFIR at 40 MS/s, BW20 below
  const int mid = kFft / 2;
  // which FFT bins are in band (not past the filter, not the DC point), and the display bin of each
  std::vector<int> dbin(kFft, -1);
  for (int s = 0; s < kFft; s++) {
    const double off = (s - mid) * bin_hz;
    if (std::fabs(off) > half || std::abs(s - mid) <= 1) continue;
    const double mhz = (centre_hz + off) / 1e6;
    const int b = static_cast<int>(std::floor((mhz - _s.span_lo_mhz) / _s.bin_mhz));
    dbin[s] = (b >= 0 && b < _nbins) ? b : -2;  // -2: in band, off the display
  }

  // power of every frame, fftshifted (index 0 is -fs/2)
  std::vector<float> P(frames * kFft);
  std::vector<cf> buf(kFft);
  for (size_t j = 0; j < frames; j++) {
    const cf *p = x + j * kFft;
    for (int i = 0; i < kFft; i++) buf[i] = p[i] * _win[i];
    fft(buf.data());
    float *row = &P[j * kFft];
    for (int k = 0; k < kFft; k++) row[(k + mid) % kFft] = std::norm(buf[k]);
  }

  // noise floor: the 25th percentile of the in-band powers, as a mean
  std::vector<float> inband;
  inband.reserve(frames * kFft);
  for (size_t j = 0; j < frames; j++)
    for (int s = 0; s < kFft; s++)
      if (dbin[s] != -1) inband.push_back(P[j * kFft + s]);
  if (inband.empty()) return;
  auto q = inband.begin() + inband.size() / 4;
  std::nth_element(inband.begin(), q, inband.end());
  const float fl = *q * kP25ToMean;
  _floor = _floor <= 0 ? fl : 0.8f * _floor + 0.2f * fl;
  const float thr = _floor * std::pow(10.0f, _s.thresh_db / 10.0f);
  const float inv_floor = 1.0f / _floor;

  const int64_t f0 = static_cast<int64_t>(sample0 / kFft);
  if (_next_f >= 0 && f0 != _next_f) end_all();  // samples missing: nothing carries over the gap
  const int64_t max_frames = static_cast<int64_t>(kMaxBurstS * fs / kFft);
  const int64_t row_len = std::max<int64_t>(1, static_cast<int64_t>(_s.row_s * fs / kFft));

  std::vector<double> bank_sum(_nbins, 0.0);
  std::vector<int> bank_cnt(_nbins, 0);
  std::vector<float> bank_max(_nbins, 0.0f);

  struct Run {
    int lo, hi;
    float peak, centroid;
  };
  std::vector<Run> runs;
  for (size_t j = 0; j < frames; j++) {
    const int64_t f = f0 + static_cast<int64_t>(j);
    const float *row = &P[j * kFft];
    // display
    for (int s = 0; s < kFft; s++) {
      const int b = dbin[s];
      if (b < 0) continue;
      const float v = row[s] * inv_floor;
      bank_sum[b] += v;
      bank_cnt[b]++;
      bank_max[b] = std::max(bank_max[b], v);
      _row_max[b] = std::max(_row_max[b], v);
    }
    if (++_row_frames >= row_len) {
      std::vector<float> r(_row_max);
      add_row(r);
      std::fill(_row_max.begin(), _row_max.end(), -1.0f);
      _row_frames = 0;
    }
    // runs of hot bins, a one-bin gap allowed inside a run
    runs.clear();
    int s = 0;
    while (s < kFft) {
      if (dbin[s] == -1 || row[s] <= thr) {
        s++;
        continue;
      }
      Run r{s, s, 0, 0};
      double wsum = 0, psum = 0;
      int e = s;
      while (e < kFft && dbin[e] != -1 &&
             (row[e] > thr || (e + 1 < kFft && dbin[e + 1] != -1 && row[e + 1] > thr && e > s))) {
        r.hi = e;
        r.peak = std::max(r.peak, row[e]);
        wsum += static_cast<double>(row[e]) * e;
        psum += row[e];
        e++;
      }
      r.centroid = psum > 0 ? static_cast<float>(wsum / psum) : static_cast<float>(s);
      // A strong signal (a handset next to the adapter: 50-60 dB over the floor) lights many bins either side
      // through the FFT window's sidelobes, which would make each packet look several MHz wide (Wi-Fi). Keep only
      // the bins within 22 dB of the run's peak, around the peak.
      if (r.peak > thr * kTrim) {
        const float cut = r.peak / kTrim;
        int pk = r.lo;
        for (int k = r.lo; k <= r.hi; k++)
          if (row[k] > row[pk]) pk = k;
        int a = pk, z = pk;
        while (a - 1 >= r.lo && row[a - 1] > cut) a--;
        while (z + 1 <= r.hi && row[z + 1] > cut) z++;
        wsum = psum = 0;
        for (int k = a; k <= z; k++) wsum += static_cast<double>(row[k]) * k, psum += row[k];
        r.lo = a;
        r.hi = z;
        r.centroid = static_cast<float>(wsum / psum);
      }
      // a lone hot bin is noise more often than not (thousands a second at this threshold): it only counts when
      // it is well over the threshold
      if (r.hi > r.lo || r.peak > 4 * thr) runs.push_back(r);
      s = e + 1;
    }
    // join the runs to bursts under way: a run that overlaps a burst's span (2 bins of slack) continues it
    for (const Run &r : runs) {
      int hit = -1;
      for (int a = 0; a < static_cast<int>(_active.size()); a++) {
        Active &b = _active[a];
        if (r.lo > b.hi + 2 || r.hi < b.lo - 2) continue;
        if (hit < 0) {
          hit = a;
        } else {  // the run bridges two bursts: one burst
          Active &h = _active[hit];
          h.first_f = std::min(h.first_f, b.first_f);
          h.lo = std::min(h.lo, b.lo);
          h.hi = std::max(h.hi, b.hi);
          h.peak = std::max(h.peak, b.peak);
          h.sum_peak_db += b.sum_peak_db;
          h.frames += b.frames;
          h.clipped |= b.clipped;
          h.centroids.insert(h.centroids.end(), b.centroids.begin(), b.centroids.end());
          for (int k = 0; k < kFft; k++) h.hits[k] = static_cast<uint16_t>(std::min(65535, h.hits[k] + b.hits[k]));
          std::sort(h.centroids.begin(), h.centroids.end());
          _active.erase(_active.begin() + a);
          a--;
        }
      }
      if (hit < 0) {
        Active b;
        b.first_f = f;
        b.lo = r.lo;
        b.hi = r.hi;
        b.hits.assign(kFft, 0);
        _active.push_back(std::move(b));
        hit = static_cast<int>(_active.size()) - 1;
      }
      Active &b = _active[hit];
      b.lo = std::min(b.lo, r.lo);
      b.hi = std::max(b.hi, r.hi);
      b.peak = std::max(b.peak, r.peak);
      if (b.centroids.empty() || b.centroids.back().first != f) {
        b.sum_peak_db += db(r.peak * inv_floor);
        b.frames++;
        b.centroids.emplace_back(f, r.centroid);
      } else if (r.peak > 0) {  // two runs of one burst in a frame: keep the stronger one's centre
        b.centroids.back().second = r.centroid;
      }
      for (int k = r.lo; k <= r.hi; k++)
        if (b.hits[k] < 65535) b.hits[k]++;
      b.last_f = f;
      if (peak >= 2040) b.clipped = true;
    }
    // bursts that have gone quiet (two empty frames), or run too long
    for (size_t a = 0; a < _active.size();) {
      Active &b = _active[a];
      if (b.last_f < f - 2 || f - b.first_f > max_frames) {
        finish(b, fs, centre_hz);
        _active.erase(_active.begin() + static_cast<long>(a));
      } else {
        a++;
      }
    }
  }
  _next_f = f0 + static_cast<int64_t>(frames);

  // spectrum: mean and peak of this bank per display bin, smoothed
  for (int b = 0; b < _nbins; b++) {
    if (!bank_cnt[b]) continue;
    const float mean = db(static_cast<float>(bank_sum[b] / bank_cnt[b]));
    const float mx = db(bank_max[b]);
    _avg_db[b] = _seen_at[b] > 0 && now_s - _seen_at[b] < 0.5 ? 0.9f * _avg_db[b] + 0.1f * mean : mean;
    _peak_db[b] = _seen_at[b] > 0 ? std::max(_peak_db[b] - 0.004f, mx) : mx;
    _seen_at[b] = now_s;
  }
}

void Detector::add_row(const std::vector<float> &row) {
  std::vector<int8_t> r(row.size());
  for (size_t i = 0; i < row.size(); i++) {
    if (row[i] < 0) {
      r[i] = -1;
    } else {
      r[i] = static_cast<int8_t>(std::clamp(static_cast<int>(std::lround(db(row[i]))), 0, 50));
    }
  }
  _rows.push_back(std::move(r));
  while (_rows.size() > 60) _rows.pop_front();
}

void Detector::end_all() {
  for (Active &a : _active) finish(a, _fs, _centre);
  _active.clear();
}

void Detector::finish(Active &a, double fs, double centre_hz) {
  if (fs <= 0) return;
  const double bin_hz = fs / kFft, frame_s = kFft / fs;
  Burst b;
  b.gen = _gen;
  b.t_s = a.first_f * frame_s;
  b.dur_s = (a.last_f - a.first_f + 1) * frame_s;
  // the span: the bins lit in at least 5 % of the burst's frames (a long burst picks up stray noise bins at its
  // edges, which would widen it with its length)
  const int need = std::max(2, static_cast<int>(0.05 * a.frames));
  int lo = a.hi, hi = a.lo;
  for (int k = a.lo; k <= a.hi; k++)
    if (a.hits[k] >= need || (a.frames < 3 && a.hits[k])) lo = std::min(lo, k), hi = std::max(hi, k);
  if (hi < lo) lo = a.lo, hi = a.hi;
  const int span = hi - lo + 1;
  // the span less the Hann window's spread (about a bin each side at this threshold)
  b.bw_mhz = std::max(1, span - 2) * bin_hz / 1e6;
  b.f_mhz = (centre_hz + ((lo + hi) / 2.0 - kFft / 2) * bin_hz) / 1e6;
  b.snr_db = db(a.peak / std::max(_floor, 1e-12f));
  b.mean_db = a.frames ? static_cast<float>(a.sum_peak_db / a.frames) : 0;
  b.clipped = a.clipped;
  if (a.frames < 2 || span < 3) return;  // a speck of noise: not a packet
  _bursts_total++;
  if (b.bw_mhz > kWideMhz) {
    _wide_total++;
    return;  // Wi-Fi and the like: counted, not kept
  }
  // chirp: from frame to frame the centre climbs by about the same amount, and falls back by about the span when a
  // symbol ends (an up-chirp wraps). Count the climbs among the steps that are not wraps.
  std::vector<float> ups;
  std::vector<int64_t> wrap_at;
  int steps = 0, wraps = 0;
  for (size_t i = 1; i < a.centroids.size(); i++) {
    if (a.centroids[i].first != a.centroids[i - 1].first + 1) continue;
    const float d = a.centroids[i].second - a.centroids[i - 1].second;
    steps++;
    if (d < -0.3f * span) {
      wraps++;
      wrap_at.push_back(a.centroids[i].first);
    } else if (d > 0.05f && d < 0.6f * span) {
      ups.push_back(d);
    }
  }
  const int nonwrap = steps - wraps;
  // A LoRa packet is at least a preamble of several symbols, so a chirp wraps at least twice; between wraps it
  // climbs about its span, and every climb is about the same (an FSK burst's centre wanders up and down instead).
  if (a.frames >= 5 && span >= 4 && nonwrap >= 3 && wraps >= 2 && ups.size() >= 0.7 * nonwrap) {
    // the spread of the climbs, robustly (a frame that straddles a wrap gives one odd step): MAD over median
    double sum = 0;
    for (float u : ups) sum += u;
    std::vector<float> v(ups);
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    const float med = v[v.size() / 2];
    for (float &u : v) u = std::fabs(u - med);
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    const double rcv = 1.4826 * v[v.size() / 2] / med;
    const double per_wrap = sum / wraps;
    if (rcv < 0.5 && per_wrap > 0.4 * span && per_wrap < 2.5 * span) {
      b.slope_hz_s = med * bin_hz / frame_s;
      b.chirp = true;
      // symbol time: the preamble's up-chirps wrap once a symbol, so the commonest gap between wraps (the payload's
      // fall anywhere); the mean of the gaps within a frame of it
      std::vector<int64_t> gaps;
      for (size_t i = 1; i < wrap_at.size(); i++) gaps.push_back(wrap_at[i] - wrap_at[i - 1]);
      int best = 0;
      double tsym = 0;
      for (int64_t g0 : gaps) {
        int c = 0;
        double sum_g = 0;
        for (int64_t g1 : gaps)
          if (std::llabs(g1 - g0) <= std::max<int64_t>(1, g0 / 10)) c++, sum_g += g1;
        if (c > best) best = c, tsym = sum_g / c;
      }
      if (best >= 3) b.tsym_s = tsym * frame_s;
    }
  }
  _done.push_back(b);
  while (_done.size() > 6000) _done.pop_front();  // the analysis looks at the last keep_s of each run
}

std::vector<Burst> Detector::bursts() const {
  std::lock_guard<std::mutex> l(_m);
  return {_done.begin(), _done.end()};
}

Detector::Link Detector::analyse(double /*now_s*/, double prefer_period_ms) const {
  // the last keep_s seconds of the run in hand (the newest burst's gen); with a sweep, of each run
  std::vector<Burst> all;
  {
    std::lock_guard<std::mutex> l(_m);
    all.assign(_done.begin(), _done.end());
  }
  Link best;
  if (all.empty()) return best;
  // per gen, the newest start time, to cut keep_s back from it
  std::vector<std::pair<uint32_t, double>> newest;
  for (const Burst &b : all) {
    auto it = std::find_if(newest.begin(), newest.end(), [&](auto &p) { return p.first == b.gen; });
    if (it == newest.end()) newest.emplace_back(b.gen, b.t_s);
    else it->second = std::max(it->second, b.t_s);
  }
  const uint32_t last_gen = all.back().gen;
  auto recent = [&](const Burst &b) {
    if (b.gen != last_gen && newest.size() > 1) {
      // other runs count only in a sweep (several recent runs); keep the last few of them
      const size_t idx = std::find_if(newest.begin(), newest.end(), [&](auto &p) { return p.first == b.gen; }) -
                         newest.begin();
      if (newest.size() - idx > 12) return false;
    }
    const double top = std::find_if(newest.begin(), newest.end(), [&](auto &p) { return p.first == b.gen; })->second;
    return top - b.t_s <= _s.keep_s;
  };

  for (int group = 0; group < 2; group++) {
    const bool chirp = group == 0;
    std::vector<const Burst *> g;
    for (const Burst &b : all) {
      if (!recent(b)) continue;
      if (chirp) {
        if (b.chirp && b.bw_mhz >= 0.25 && b.bw_mhz <= 2.4 && b.dur_s <= 14e-3) g.push_back(&b);
      } else if (!b.chirp && b.bw_mhz >= 0.5 && b.bw_mhz <= 2.2 && b.dur_s >= 40e-6 && b.dur_s <= 300e-6) {
        g.push_back(&b);
      }
    }
    if (g.size() < 12) continue;
    // phase coherence of the start times on period P (ms), summed per run
    auto coherence = [&](double P) {
      double tot = 0, n = 0;
      std::vector<std::pair<uint32_t, std::complex<double>>> sums;
      std::vector<int> counts;
      for (const Burst *b : g) {
        const double ph = 2 * kPi * std::fmod(b->t_s * 1e3, P) / P;
        auto it = std::find_if(sums.begin(), sums.end(), [&](auto &p) { return p.first == b->gen; });
        if (it == sums.end()) {
          sums.emplace_back(b->gen, std::polar(1.0, ph));
          counts.push_back(1);
        } else {
          it->second += std::polar(1.0, ph);
          counts[it - sums.begin()]++;
        }
      }
      for (size_t i = 0; i < sums.size(); i++) {
        if (counts[i] < 3) continue;
        tot += std::abs(sums[i].second);
        n += counts[i];
      }
      return n > 0 ? tot / n : 0.0;
    };
    double period = 0, coh = 0;
    const double *ps = chirp ? kChirpPeriods : kFlrcPeriods;
    const size_t np = chirp ? std::size(kChirpPeriods) : std::size(kFlrcPeriods);
    for (size_t i = 0; i < np && !period; i++) {
      double c = 0, at = ps[i];
      for (int k = -5; k <= 5; k++) {  // the two clocks differ by a few ppm: look a little either side
        const double P = ps[i] * (1 + k * 1e-3);
        const double v = coherence(P);
        if (v > c) c = v, at = P;
      }
      const bool kept = prefer_period_ms > 0 && std::fabs(ps[i] - prefer_period_ms) < 0.01 * prefer_period_ms;
      if (c >= (kept ? 0.45 : 0.6)) period = at, coh = c;
    }
    if (!period) continue;

    Link L;
    L.found = true;
    L.chirp = chirp;
    L.period_ms = period;
    L.coherence = coh;
    L.n = static_cast<int>(g.size());
    L.confidence = coh * std::min(1.0, g.size() / 30.0);
    // span of time the group covers (per run, summed)
    double covered = 0;
    for (auto &p : newest) {
      double lo = 1e18, hi = -1e18;
      for (const Burst *b : g)
        if (b->gen == p.first) lo = std::min(lo, b->t_s), hi = std::max(hi, b->t_s);
      if (hi > lo) covered += hi - lo;
    }
    L.seen_per_s = covered > 0.05 ? g.size() / covered : 0;
    std::vector<double> bw, dur, slope;
    std::vector<float> pw;
    std::vector<double> centres;
    for (const Burst *b : g) {
      bw.push_back(b->bw_mhz);
      dur.push_back(b->dur_s);
      if (b->chirp) slope.push_back(b->slope_hz_s);
      pw.push_back(b->mean_db);
      centres.push_back(b->f_mhz);
    }
    auto median = [](std::vector<double> v) {
      if (v.empty()) return 0.0;
      std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
      return v[v.size() / 2];
    };
    L.bw_mhz = median(bw);
    L.dur_ms = median(dur) * 1e3;
    if (chirp && !slope.empty()) {
      // bandwidth = slope x symbol time, snapped to the SX1280's LoRa bandwidths (ELRS 2.4 GHz uses 812.5 kHz);
      // then SF from BW^2 / 2^SF = slope. Neither needs the burst's measured width (which the FFT blurs).
      std::vector<double> bws;
      for (const Burst *b : g)
        if (b->chirp && b->tsym_s > 0) bws.push_back(b->slope_hz_s * b->tsym_s);
      const double s = median(slope);
      if (!bws.empty() && s > 0) {
        const double bw = median(bws);
        double B = 812.5e3, err = 1e9;
        for (double opt : {203.125e3, 406.25e3, 812.5e3, 1625e3}) {
          const double e = std::fabs(std::log(bw / opt));
          if (e < err) err = e, B = opt;
        }
        L.bw_mhz = B / 1e6;
        L.sf = std::clamp(static_cast<int>(std::lround(std::log2(B * B / s))), 5, 12);
      }
    }
    // two clusters of power (handset and receiver telemetry)
    {
      float lo = *std::min_element(pw.begin(), pw.end()), hi = *std::max_element(pw.begin(), pw.end());
      float c1 = lo, c2 = hi;
      int n1 = 0, n2 = 0;
      for (int it = 0; it < 12; it++) {
        double s1 = 0, s2 = 0;
        n1 = n2 = 0;
        for (float v : pw) {
          if (std::fabs(v - c1) <= std::fabs(v - c2)) s1 += v, n1++;
          else s2 += v, n2++;
        }
        if (n1) c1 = static_cast<float>(s1 / n1);
        if (n2) c2 = static_cast<float>(s2 / n2);
      }
      const double minor = static_cast<double>(std::min(n1, n2)) / pw.size();
      if (n1 && n2 && std::fabs(c2 - c1) >= 5 && minor >= 0.03) {
        // the bigger cluster is the main transmitter (the handset, usually); the other is the second side of the
        // link (the receiver's telemetry), or the handset again if the adapter is nearer the model
        L.main_db = n1 >= n2 ? c1 : c2;
        L.other_db = n1 >= n2 ? c2 : c1;
        L.other_share = minor;
      } else {
        L.main_db = static_cast<float>(std::accumulate(pw.begin(), pw.end(), 0.0) / pw.size());
      }
    }
    // the channels it was heard on (merged within 0.4 MHz) and their spacing
    std::sort(centres.begin(), centres.end());
    std::vector<double> ch;
    for (double c : centres)
      if (ch.empty() || c - ch.back() > 0.4) ch.push_back(c);
    L.channels = static_cast<int>(ch.size());
    std::vector<double> gaps;
    for (size_t i = 1; i < ch.size(); i++) gaps.push_back(ch[i] - ch[i - 1]);
    L.spacing_mhz = median(gaps);
    if (chirp && !L.sf) continue;  // chirps whose symbols could not be timed: not a LoRa link
    L.mode = chirp ? chirp_mode(period, L.sf) : flrc_mode(period);
    // the group with more packets behind it wins (an FSK link puts a few of its thousands of bursts in the chirp
    // group by chance, and a LoRa link a few in the FSK one)
    if (!best.found || L.n * L.confidence > best.n * best.confidence) best = L;
  }
  return best;
}

std::string Detector::json(double now_s) {
  constexpr double kHoldS = 5;
  double prefer = 0;
  {
    std::lock_guard<std::mutex> l(_m);
    if (_held.found && now_s - _held_at < kHoldS) prefer = _held.period_ms;
  }
  Link L = analyse(now_s, prefer);
  std::lock_guard<std::mutex> l(_m);
  double age = 0;
  if (L.found) {
    _held = L;
    _held_at = now_s;
  } else if (_held.found && now_s - _held_at < kHoldS) {
    L = _held;
    age = now_s - _held_at;
  }
  std::string o = "{\"centre_mhz\":" + num(_centre / 1e6, 1) + ",\"fs_msps\":" + num(_fs / 1e6, 1) +
                  ",\"floor_db\":" + num(db(_floor), 1) + ",\"lo_mhz\":" + num(_s.span_lo_mhz, 2) +
                  ",\"bin_mhz\":" + num(_s.bin_mhz, 3) + ",\"clip\":" + (_clip_peak ? "true" : "false") +
                  ",\"bursts_total\":" + std::to_string(_bursts_total) + ",\"wide_total\":" +
                  std::to_string(_wide_total);
  auto arr = [&](const std::vector<float> &v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++) {
      const bool seen = _seen_at[i] > 0 && now_s - _seen_at[i] < 30;
      s += (i ? "," : "") + (seen ? std::to_string(static_cast<int>(std::lround(std::max(0.0f, v[i])))) : "-1");
    }
    return s + "]";
  };
  o += ",\"avg\":" + arr(_avg_db) + ",\"peak\":" + arr(_peak_db) + ",\"rows\":[";
  for (size_t r = 0; r < _rows.size(); r++) {
    o += r ? ",[" : "[";
    for (size_t i = 0; i < _rows[r].size(); i++) o += (i ? "," : "") + std::to_string(_rows[r][i]);
    o += "]";
  }
  _rows.clear();
  o += "],\"recent\":[";
  int k = 0;
  for (auto it = _done.rbegin(); it != _done.rend() && k < 60; ++it) {
    if (it->gen != _gen) break;
    o += (k++ ? "," : "") + std::string("{\"f\":") + num(it->f_mhz, 2) + ",\"bw\":" + num(it->bw_mhz, 2) +
         ",\"us\":" + num(it->dur_s * 1e6, 0) + ",\"db\":" + num(it->mean_db, 1) +
         ",\"chirp\":" + (it->chirp ? "true" : "false") + "}";
  }
  o += "],\"link\":{\"found\":" + std::string(L.found ? "true" : "false");
  if (L.found) {
    o += ",\"chirp\":" + std::string(L.chirp ? "true" : "false") + ",\"mode\":\"" + L.mode + "\",\"rate_hz\":" +
         num(1000.0 / L.period_ms, 1) + ",\"period_ms\":" + num(L.period_ms, 3) + ",\"sf\":" +
         std::to_string(L.sf) + ",\"bw_mhz\":" + num(L.bw_mhz, 2) + ",\"dur_ms\":" + num(L.dur_ms, 3) +
         ",\"seen_per_s\":" + num(L.seen_per_s, 1) + ",\"n\":" + std::to_string(L.n) + ",\"channels\":" +
         std::to_string(L.channels) + ",\"spacing_mhz\":" + num(L.spacing_mhz, 2) + ",\"main_db\":" +
         num(L.main_db, 1) + ",\"other_db\":" + num(L.other_db, 1) + ",\"other_share\":" + num(L.other_share, 3) +
         ",\"coherence\":" + num(L.coherence, 2) + ",\"confidence\":" + num(L.confidence, 2) +
         ",\"age_s\":" + num(age, 1);
  }
  return o + "}}";
}

}  // namespace elrs
