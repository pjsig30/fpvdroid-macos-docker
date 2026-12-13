// ELRS 2.4 GHz monitor (elrs_monitor.h).
#include "elrs_monitor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "receiver.h"
#include "stream88xx.h"  // la_i / la_q

namespace elrs {

namespace {

double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string jstr(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}

constexpr size_t kQueueMax = 48;  // ~20 ms at 20 MS/s: past that the DSP thread is behind, and banks are dropped
// The band in four 20 MS/s windows (Wi-Fi channels 1, 5, 9, 13): ~2403-2481 MHz with small gaps between them.
const std::vector<double> kSweepCentres = {2412e6, 2432e6, 2452e6, 2472e6};
constexpr double kSweepDwellS = 0.3, kSweepGapS = 0.03;

}  // namespace

Monitor::Monitor() = default;

Monitor::~Monitor() { close(); }

void Monitor::open(int rate_sel, int fd) {
  close();
  auto log = std::make_shared<Logger>();
  log->set_level(Logger::Level::Warn);
  auto rx = std::make_unique<wsdr::Receiver>(log);
  wsdr::RxSettings s;
  s.freq = _watch_mhz * 1e6;
  s.rate_sel = rate_sel;
  s.wide = true;
  s.agc = false;  // fixed gain: the chip's AGC would change the level from packet to packet
  s.gain_db = _gain_db;
  rx->open(wsdr::kPid8812bu, s, -1, {}, fd);
  const auto caps = rx->caps();
  if (!caps.superspeed && rate_sel < caps.min_rate_sel) {
    s.rate_sel = caps.min_rate_sel;  // USB 2: only the slower rates stream
    rx->set(s);
  }
  _rate_sel = s.rate_sel;
  _usb3 = caps.superspeed;
  _chip = caps.chip;
  _gain_max = caps.gain_max;
  _rx = std::move(rx);
  _det.reset();
  _banks = 0;
  _dropped = 0;
  _auto_gain = true;
  _run = true;
  _dsp = std::thread([this] { dsp_loop(); });
  _rx->start([this](const uint8_t *b, size_t n, const wsdr::BankMeta &m) { on_bank(b, n, m); });
  _mode = "watch";
  _open = true;
}

void Monitor::close() {
  _open = false;
  if (_rx) {
    _rx->stop();
    _rx->close();
    _rx.reset();
  }
  if (_dsp.joinable()) {
    {
      std::lock_guard<std::mutex> l(_m);
      _run = false;
    }
    _cv.notify_all();
    _dsp.join();
  }
  std::lock_guard<std::mutex> l(_m);
  _q.clear();
  _mode = "idle";
}

void Monitor::watch(double mhz) {
  if (!_rx) return;
  _watch_mhz = std::clamp(mhz, 2402.0, 2482.0);
  _rx->sweep({}, 0);
  auto s = _rx->settings();
  s.freq = _watch_mhz * 1e6;
  s.centre = 0;
  _rx->set(s);
  _mode = "watch";
}

void Monitor::sweep() {
  if (!_rx) return;
  _rx->sweep(kSweepCentres, kSweepDwellS, kSweepGapS);
  _mode = "sweep";
}

void Monitor::set_gain(double db) {
  _auto_gain = false;
  apply_gain(db);
}

void Monitor::apply_gain(double db) {
  _gain_db = std::clamp(db, 0.0, _gain_max > 0 ? _gain_max : 60.0);
  if (!_rx) return;
  auto s = _rx->settings();
  s.gain_db = _gain_db;
  _rx->set(s);  // the 8812BU takes a gain change while it streams, without a restart
}

void Monitor::capture(double seconds, CaptureSink sink) {
  std::lock_guard<std::mutex> l(_cm);
  const double fs = wsdr::Receiver::rate_of(_rate_sel);
  _cap_want = static_cast<size_t>(std::clamp(seconds, 0.01, 2.0) * fs);
  _cap.clear();
  _cap.reserve(_cap_want * 2);
  _cap_gen = 0;
  _cap_sink = std::move(sink);
}

// USB event thread: copy and go.
void Monitor::on_bank(const uint8_t *b, size_t n, const wsdr::BankMeta &m) {
  _banks++;
  std::unique_lock<std::mutex> l(_m);
  if (_q.size() >= kQueueMax) {
    _dropped++;
    return;
  }
  std::vector<uint8_t> buf;
  if (!_spare.empty()) {
    buf = std::move(_spare.back());
    _spare.pop_back();
  }
  buf.assign(b, b + n);
  _q.push_back(Bank{std::move(buf), m.seq, m.gen, m.fs, m.centre_hz, m.gain_db});
  l.unlock();
  _cv.notify_one();
}

void Monitor::dsp_loop() {
  std::vector<cf> iq;
  double busy = 0, t_mark = steady_s();
  // automatic gain: clipped banks per half second, and when the samples were last strong
  int ag_banks = 0, ag_clipped = 0;
  double ag_mark = t_mark, ag_changed = t_mark, ag_loud = t_mark;
  for (;;) {
    Bank b;
    {
      std::unique_lock<std::mutex> l(_m);
      _cv.wait(l, [&] { return !_q.empty() || !_run; });
      if (!_run) return;
      b = std::move(_q.front());
      _q.pop_front();
    }
    const double t0 = steady_s();
    const size_t n = b.data.size() / 8;
    iq.resize(n);
    int peak = 0;
    std::vector<int16_t> *cap = nullptr;
    {
      std::lock_guard<std::mutex> l(_cm);
      if (_cap_sink && _cap.size() < _cap_want * 2) {
        if (_cap.empty()) _cap_gen = b.gen, _cap_fs = b.fs, _cap_centre = b.centre_hz, _cap_gain = b.gain_db;
        if (b.gen == _cap_gen) cap = &_cap;
        else _cap.clear();  // the stream restarted under the capture: start it again
      }
    }
    for (size_t i = 0; i < n; i++) {
      uint64_t w;
      std::memcpy(&w, b.data.data() + 8 * i, 8);
      const int I = wsdr::la_i(w), Q = wsdr::la_q(w);
      peak = std::max(peak, std::max(std::abs(I), std::abs(Q)));
      iq[i] = cf(static_cast<float>(I), static_cast<float>(Q));
      if (cap && cap->size() < _cap_want * 2) {
        cap->push_back(static_cast<int16_t>(I * 16));
        cap->push_back(static_cast<int16_t>(Q * 16));
      }
    }
    if (cap) {
      std::lock_guard<std::mutex> l(_cm);
      if (_cap.size() >= _cap_want * 2 && _cap_sink) {
        auto sink = std::move(_cap_sink);
        _cap_sink = nullptr;
        sink(std::move(_cap), _cap_fs, _cap_centre, _cap_gain);
        _cap = {};
      }
    }
    _det.process(iq.data(), n, b.fs, b.centre_hz, b.gen, b.seq * n, t0, peak);
    {
      std::lock_guard<std::mutex> l(_m);
      if (_spare.size() < kQueueMax) _spare.push_back(std::move(b.data));
    }
    const double t1 = steady_s();
    if (_auto_gain) {
      ag_banks++;
      if (peak >= 2040) ag_clipped++;
      if (peak >= 500) ag_loud = t1;  // a quarter of full scale: room for ~12 dB more, not for a step up
      if (t1 - ag_mark >= 0.5) {
        if (ag_clipped * 200 > ag_banks && _gain_db > 0) {
          apply_gain(_gain_db - 4);
          ag_changed = t1;
        } else if (t1 - ag_loud > 3 && t1 - ag_changed > 3 && _gain_db < 40) {
          apply_gain(_gain_db + 2);
          ag_changed = t1;
        }
        ag_banks = ag_clipped = 0;
        ag_mark = t1;
      }
    }
    busy += t1 - t0;
    if (t1 - t_mark >= 1.0) {
      _load = busy / (t1 - t_mark);
      busy = 0;
      t_mark = t1;
    }
  }
}

std::string Monitor::json() {
  const double now = steady_s();
  std::string rx_state = "closed", rx_error;
  uint64_t restarts = 0;
  if (_rx) {
    const auto st = _rx->status();
    rx_state = wsdr::rx_state_name(st.state);
    rx_error = st.error;
    restarts = st.restarts;
  }
  char head[512];
  std::snprintf(head, sizeof head,
                "{\"open\":%s,\"usb3\":%s,\"chip\":%s,\"rx_state\":%s,\"rx_error\":%s,\"mode\":\"%s\","
                "\"watch_mhz\":%.1f,\"msps\":%.0f,\"gain_db\":%.1f,\"gain_max\":%.1f,\"auto_gain\":%s,\"banks\":%llu,\"dropped\":%llu,"
                "\"restarts\":%llu,\"load\":%.2f,\"capturing\":%s,",
                _open ? "true" : "false", _usb3 ? "true" : "false", jstr(_chip).c_str(), jstr(rx_state).c_str(),
                jstr(rx_error).c_str(), _mode.load(), _watch_mhz, wsdr::Receiver::rate_of(_rate_sel) / 1e6, _gain_db.load(),
                _gain_max, _auto_gain ? "true" : "false", static_cast<unsigned long long>(_banks.load()),
                static_cast<unsigned long long>(_dropped.load()), static_cast<unsigned long long>(restarts),
                _load.load(), [&] {
                  std::lock_guard<std::mutex> l(_cm);
                  return _cap_sink ? "true" : "false";
                }());
  return std::string(head) + "\"det\":" + _det.json(now) + "}";
}

}  // namespace elrs
