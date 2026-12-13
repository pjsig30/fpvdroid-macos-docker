// ELRS 2.4 GHz monitor: one RTL8812BU (wifi-sdr Receiver) tuned to 2.4 GHz, feeding elrs::Detector.
//
// The Receiver's sink only copies banks into a queue (wifi-sdr's rule: it runs on the USB event thread); a DSP
// thread unpacks path A and runs the detector. When the DSP thread falls behind, whole banks are dropped: the
// detector sees the gap (BankMeta::seq counts dropped banks) and its timing stays right.
//
// Modes:
//   watch(mhz)  one window, 20 MS/s around mhz (about 18 MHz of the band at once): the link analysis needs this
//   sweep()     the band in four windows (2412, 2432, 2452, 2472 MHz), 0.3 s each, for the spectrum overview
// capture(s)   saves s seconds of the watched window as 16-bit I/Q (12-bit ADC << 4) for offline decoding.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "elrs_detect.h"

namespace wsdr {
class Receiver;
struct BankMeta;
}  // namespace wsdr

namespace elrs {

class Monitor {
public:
  // A finished capture: interleaved int16 I,Q of path A, its rate, hardware centre and gain.
  using CaptureSink = std::function<void(std::vector<int16_t> &&iq, double fs, double centre_hz, double gain_db)>;

  Monitor();
  ~Monitor();
  Monitor(const Monitor &) = delete;
  Monitor &operator=(const Monitor &) = delete;

  // rate_sel: 2 = 20 MS/s (WebUSB's most), 1 = 40 MS/s (USB 3, native). Blocking (~3-5 s chip bring-up).
  // Throws std::exception with a message for people.
  void open(int rate_sel = 2, int fd = -1);
  void close();
  bool is_open() const { return _open; }
  void watch(double mhz);
  void sweep();
  void set_gain(double db);  // fixed gain, dB (0..gain_max); turns automatic gain off
  // Automatic gain (on after open()): down 4 dB while the ADC clips (a handset next to the adapter overloads it,
  // and clipping smears every packet across the band), back up 2 dB at a time after 3 s without strong signals.
  void set_auto_gain() { _auto_gain = true; }
  void capture(double seconds, CaptureSink sink);
  std::string json();

private:
  struct Bank {
    std::vector<uint8_t> data;
    uint64_t seq;
    uint32_t gen;
    double fs, centre_hz, gain_db;
  };
  void on_bank(const uint8_t *b, size_t n, const wsdr::BankMeta &m);
  void dsp_loop();
  void apply_gain(double db);  // (any thread)

  std::unique_ptr<wsdr::Receiver> _rx;
  Detector _det;
  std::atomic<bool> _open{false}, _run{false};
  std::thread _dsp;
  std::mutex _m;
  std::condition_variable _cv;
  std::deque<Bank> _q;
  std::vector<std::vector<uint8_t>> _spare;  // recycled bank buffers
  std::atomic<uint64_t> _banks{0}, _dropped{0};
  std::atomic<double> _load{0};
  std::atomic<const char *> _mode{"idle"};  // (read by the status thread)
  std::string _chip;
  double _watch_mhz = 2440, _gain_max = 0;
  std::atomic<double> _gain_db{30};
  std::atomic<bool> _auto_gain{true};
  int _rate_sel = 2;
  bool _usb3 = false;
  // capture
  std::mutex _cm;
  CaptureSink _cap_sink;
  std::vector<int16_t> _cap;
  size_t _cap_want = 0;
  uint32_t _cap_gen = 0;
  double _cap_fs = 0, _cap_centre = 0, _cap_gain = 0;
};

}  // namespace elrs
