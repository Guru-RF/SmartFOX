// Host tests only (test/host/audio_tests.cpp): the audio sink as the fox's
// players use it, modelled after arduino-pico's PWMAudio and its
// AudioBufferManager: a ring of buffers of 'words' samples each. Two are
// with the DMA at any time (the one playing and the one latched to play
// next); a buffer goes to the DMA only when it has been filled whole; when
// none is filled the DMA plays silence for one buffer's time. end() drops
// whatever has not left the pin. Samples leave at the sample rate, on the
// test's clock (shimMillis). What left the pin is kept in 'out'.
#pragma once
#include <Arduino.h>
#include <deque>
#include <vector>

class PWMAudio {
public:
  explicit PWMAudio(int) {}
  bool setBuffers(size_t buffers, size_t bufferWords) {
    if (_running || buffers < 3 || bufferWords < 8)
      return false;
    _buffers = buffers;
    _words = bufferWords;
    return true;
  }
  bool setPin(int) { return !_running; }
  bool begin(long rate) {
    if (_running)
      return false;
    _running = true;
    _rate = rate;
    _t0 = shimMillis;
    _clock = 0;
    _empty = _buffers;
    _filled.clear();
    _user.clear();
    _active[0].clear();
    _active[1].clear();
    _real[0] = _real[1] = false;
    _play = 0;
    _off = 0;
    begins++;
    lastRate = rate;
    lastWords = _words;
    return true;
  }
  bool end() {
    if (_running) {
      sync();
      size_t left = _user.size();
      for (auto &b : _filled)
        left += b.size();
      for (int i = 0; i < 2; i++)
        if (_real[i])
          left += _active[i].size() - (i == _play ? _off : 0);
      lostAtEnd += left;
      _running = false;
      ends++;
    }
    return true;
  }
  int availableForWrite() {
    if (!_running)
      return 0;
    sync();
    if (_empty == 0)
      return 0;
    return (int)((_words - _user.size() + (_empty - 1) * _words) * 4);
  }
  size_t write(int16_t v, bool = true) {
    if (!_running)
      return 0;
    sync();
    if (_empty == 0) {
      refused++;
      return 0;
    }
    _user.push_back(v);
    written++;
    if (_user.size() == _words) {
      _filled.push_back(_user);
      _user.clear();
      _empty--;
    }
    return 1;
  }
  // Everything written has left the pin (nothing queued, nothing half played).
  bool drained() {
    sync();
    return _filled.empty() && _user.empty() && !_real[0] && !_real[1];
  }

  // (as the core's: true when silence was played since asked last)
  bool getUnderflow() {
    sync();
    bool h = _under;
    _under = false;
    return h;
  }

  // ---- for the tests
  std::vector<int16_t> out; // every sample that left the pin, in order
  unsigned long written = 0, refused = 0, lostAtEnd = 0, silentWords = 0;
  int begins = 0, ends = 0;
  long lastRate = 0;
  size_t lastWords = 0;
  long freezeAfter = -1; // the DMA stops for good after this many samples left the pin
  void reset() { *this = PWMAudio(0); }

private:
  bool _running = false;
  bool _under = false;
  size_t _buffers = 8, _words = 64;
  long _rate = 48000;
  unsigned long _t0 = 0;
  unsigned long long _clock = 0; // sample periods the DMA has run
  size_t _empty = 0;
  std::deque<std::vector<int16_t>> _filled;
  std::vector<int16_t> _user;
  std::vector<int16_t> _active[2];
  bool _real[2] = {false, false};
  int _play = 0;
  size_t _off = 0;
  void sync() {
    unsigned long long due = (unsigned long long)(shimMillis - _t0) * (unsigned long long)_rate / 1000;
    while (_clock < due) {
      if (freezeAfter >= 0 && (long)out.size() >= freezeAfter)
        return; // the sink takes nothing any more
      if (_real[_play])
        out.push_back(_active[_play][_off]);
      else {
        silentWords++;
        _under = true;
      }
      _off++;
      _clock++;
      if (_off == _words) {
        // this buffer is through: it goes back, the next filled one (or
        // silence) is latched in its place, and the other one plays
        if (_real[_play])
          _empty++;
        if (!_filled.empty()) {
          _active[_play] = _filled.front();
          _filled.pop_front();
          _real[_play] = true;
        } else {
          _real[_play] = false;
        }
        _play ^= 1;
        _off = 0;
      }
    }
  }
};
