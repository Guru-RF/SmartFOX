// Host tests only (test/host/audio_tests.cpp): the drive as the fox's audio
// players read it. Files are byte strings in memory.
#pragma once
#include <Arduino.h>
#include <map>
#include <string>
#include <vector>
inline std::map<std::string, std::string> shimFiles; // "/name" -> bytes
inline long shimReadFailAt = -1; // a read at or beyond this offset fails (any file)
inline unsigned long shimBytesRead = 0; // bytes handed out, all files
class File {
public:
  File() {}
  explicit File(const std::string *d) : _d(d) {}
  explicit operator bool() const { return _d != nullptr; }
  size_t size() const { return _d ? _d->size() : 0; }
  size_t position() const { return _pos; }
  int available() const { return _d && _pos < _d->size() ? (int)(_d->size() - _pos) : 0; }
  bool seek(size_t p) {
    if (!_d || p > _d->size())
      return false;
    _pos = p;
    return true;
  }
  int read() {
    uint8_t b;
    return read(&b, 1) == 1 ? b : -1;
  }
  int read(uint8_t *buf, size_t n) {
    if (!_d)
      return -1;
    if (shimReadFailAt >= 0 && (long)_pos >= shimReadFailAt)
      return -1;
    size_t have = _d->size() - _pos;
    if (n > have)
      n = have;
    memcpy(buf, _d->data() + _pos, n);
    _pos += n;
    shimBytesRead += n;
    return (int)n;
  }
  void close() { _d = nullptr; }

private:
  const std::string *_d = nullptr;
  size_t _pos = 0;
};
struct ShimFatFS {
  File open(const char *path, const char *) {
    auto it = shimFiles.find(path);
    return it == shimFiles.end() ? File() : File(&it->second);
  }
};
inline ShimFatFS FatFS;
