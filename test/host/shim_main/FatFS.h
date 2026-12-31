// Host tests only (test/host/main_tests.cpp): the fox's drive in memory, with
// every call the firmware makes of arduino-pico's FatFS library. Names are
// compared without regard to case, as FatFs does; a drive that is not mounted
// gives nothing. Names of files and of folders are full paths ("/demo.wav",
// "/presets").
#pragma once
#include <Arduino.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>
struct ShimNoCase {
  bool operator()(const std::string &a, const std::string &b) const { return strcasecmp(a.c_str(), b.c_str()) < 0; }
};
typedef std::map<std::string, std::string, ShimNoCase> ShimFiles;
inline ShimFiles shimFiles;                   // "/name" -> bytes
inline std::set<std::string, ShimNoCase> shimDirs; // "/presets"
inline bool shimMounted = false;
inline bool shimHasFat = true; // there is a file system to mount
inline bool shimFlashBlank = false; // ... and none, on flash that is erased
inline int shimFormats = 0;
// The size of the drive in clusters of 512 bytes, as the fox has them. -1: it is
// never full.
inline long shimClusters = -1;
inline long shimClustersUsed() {
  long n = (long)shimDirs.size();
  for (auto &f : shimFiles)
    n += (long)((f.second.size() + 511) / 512);
  return n;
}
// Files with the read-only attribute: FatFs renames them, but neither deletes nor
// writes them.
inline std::set<std::string, ShimNoCase> shimReadOnly;
// Files without the archive attribute. FatFs gives it to every file it writes, and
// keeps it as it is when it renames one.
inline std::set<std::string, ShimNoCase> shimNoArchive;
inline long shimReadFailAt = -1;        // as shim_audio/FatFS.h
inline unsigned long shimBytesRead = 0;

class File : public Print {
public:
  using Print::write;
  File() {}
  File(const std::string &name, bool w) : _name(name), _open(true), _w(w) {}
  explicit operator bool() const { return _open; }
  size_t size() const { return _open ? bytes().size() : 0; }
  size_t position() const { return _pos; }
  int available() const { return (int)(size() - _pos); }
  bool seek(size_t p) {
    if (!_open || p > size())
      return false;
    _pos = p;
    return true;
  }
  int read() {
    uint8_t b;
    return read(&b, 1) == 1 ? b : -1;
  }
  int read(uint8_t *buf, size_t n) {
    if (!_open || (shimReadFailAt >= 0 && (long)_pos >= shimReadFailAt))
      return -1;
    size_t have = size() - _pos;
    if (n > have)
      n = have;
    memcpy(buf, bytes().data() + _pos, n);
    _pos += n;
    shimBytesRead += n;
    return (int)n;
  }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *b, size_t n) override {
    if (!_open || !_w || !shimMounted)
      return 0;
    std::string &data = shimFiles[_name];
    if (shimClusters >= 0) // full: FatFs writes what fits, and says how much that was
      n = std::min(n, (512 - data.size() % 512) % 512 + 512 * (size_t)std::max(0L, shimClusters - shimClustersUsed()));
    data.append((const char *)b, n);
    return n;
  }
  void close() { _open = false; }

private:
  std::string _name;
  bool _open = false, _w = false;
  size_t _pos = 0;
  const std::string &bytes() const {
    static const std::string none;
    auto it = shimFiles.find(_name);
    return it == shimFiles.end() ? none : it->second;
  }
};

class Dir {
public:
  struct Entry {
    std::string name;
    bool dir;
    size_t size;
  };
  std::vector<Entry> list;
  bool next() { return ++_at < (int)list.size(); }
  String fileName() const { return String(list[(size_t)_at].name.c_str()); }
  size_t fileSize() const { return list[(size_t)_at].size; }
  bool isDirectory() const { return list[(size_t)_at].dir; }

private:
  int _at = -1;
};

struct FSInfo {
  uint64_t totalBytes = 0, usedBytes = 0;
};
struct FatFSConfig {
  bool format;
  explicit FatFSConfig(bool f) : format(f) {}
};

struct ShimFatFS {
  bool autoFormat = true; // the core's own default: a failed mount formats
  void setConfig(const FatFSConfig &c) { autoFormat = c.format; }
  bool begin() {
    if (!shimHasFat && autoFormat)
      format();
    return shimMounted = shimHasFat;
  }
  void end() { shimMounted = false; }
  bool format() {
    shimFormats++;
    shimFiles.clear();
    shimDirs.clear();
    shimHasFat = true;
    return true;
  }
  bool info(FSInfo &i) {
    i.totalBytes = shimClusters < 0 ? 1500000 : 512 * (uint64_t)shimClusters;
    i.usedBytes = 0;
    for (auto &f : shimFiles)
      i.usedBytes += f.second.size();
    return shimMounted;
  }
  bool exists(const char *p) { return shimMounted && (shimFiles.count(p) || shimDirs.count(p)); }
  File open(const char *p, const char *mode) {
    if (!shimMounted || shimDirs.count(p))
      return File();
    if (*mode == 'w') {
      if (shimReadOnly.count(p))
        return File();
      shimFiles[p] = "";
      shimNoArchive.erase(p);
      return File(p, true);
    }
    return shimFiles.count(p) ? File(p, false) : File();
  }
  bool remove(const char *p) {
    if (!shimMounted || shimReadOnly.count(p) || !shimFiles.erase(p))
      return false;
    shimNoArchive.erase(p);
    return true;
  }
  bool rename(const char *a, const char *b) {
    auto it = shimFiles.find(a);
    if (!shimMounted || it == shimFiles.end() || exists(b))
      return false; // (FatFs does not rename over a file)
    std::string d = it->second;
    shimFiles.erase(it);
    shimFiles[b] = d;
    if (shimReadOnly.erase(a))
      shimReadOnly.insert(b);
    if (shimNoArchive.erase(a))
      shimNoArchive.insert(b);
    return true;
  }
  bool mkdir(const char *p) { return shimMounted && shimDirs.insert(p).second; }
  bool rmdir(const char *p) { return shimMounted && shimDirs.erase(p) > 0; }
  Dir openDir(const char *path) {
    Dir d;
    if (!shimMounted)
      return d;
    std::string at = path;
    if (at.back() != '/')
      at += '/';
    auto here = [&](const std::string &p) { return p.size() > at.size() && strncasecmp(p.c_str(), at.c_str(), at.size()) == 0 && p.find('/', at.size()) == std::string::npos; };
    for (auto &p : shimDirs)
      if (here(p))
        d.list.push_back({p.substr(at.size()), true, 0});
    for (auto &f : shimFiles)
      if (here(f.first))
        d.list.push_back({f.first.substr(at.size()), false, f.second.size()});
    return d;
  }
};
inline ShimFatFS FatFS;
#define AM_RDO 0x01
#define AM_ARC 0x20
namespace fatfs {
enum FRESULT { FR_OK = 0, FR_NO_FILE = 4 };
struct FILINFO {
  uint8_t fattrib;
};
inline int f_setlabel(const char *) { return 0; }
inline FRESULT f_stat(const char *p, FILINFO *f) {
  if (!FatFS.exists(p))
    return FR_NO_FILE;
  f->fattrib = (uint8_t)((shimReadOnly.count(p) ? AM_RDO : 0) | (shimNoArchive.count(p) ? 0 : AM_ARC));
  return FR_OK;
}
inline FRESULT f_chmod(const char *p, uint8_t attr, uint8_t mask) {
  if (!FatFS.exists(p))
    return FR_NO_FILE;
  if (mask & AM_RDO)
    attr & AM_RDO ? (void)shimReadOnly.insert(p) : (void)shimReadOnly.erase(p);
  if (mask & AM_ARC)
    attr & AM_ARC ? (void)shimNoArchive.erase(p) : (void)shimNoArchive.insert(p);
  return FR_OK;
}
} // namespace fatfs
