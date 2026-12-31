// storage.cpp on the core's FatFs (fat_tests.cpp).
#pragma once
#include <Arduino.h>
#include <ff.h>

struct File {
  fatfs::FIL fd;
  bool open_ = false;
  File() = default;
  File(const char *path, bool write) { open_ = fatfs::f_open(&fd, path, write ? (FA_WRITE | FA_CREATE_ALWAYS) : FA_READ) == fatfs::FR_OK; }
  explicit operator bool() const { return open_; }
  size_t write(const uint8_t *buf, size_t n) {
    fatfs::UINT bw = 0;
    return fatfs::f_write(&fd, buf, (fatfs::UINT)n, &bw) == fatfs::FR_OK ? bw : (size_t)-1;
  }
  int read(uint8_t *buf, size_t n) {
    fatfs::UINT br = 0;
    return fatfs::f_read(&fd, buf, (fatfs::UINT)n, &br) == fatfs::FR_OK ? (int)br : -1;
  }
  size_t size() { return (size_t)f_size(&fd); }
  void close() {
    if (open_)
      fatfs::f_close(&fd);
    open_ = false;
  }
};

struct Dir {
  fatfs::DIR d;
  fatfs::FILINFO f;
  bool open_ = false;
  bool next() { return open_ && fatfs::f_readdir(&d, &f) == fatfs::FR_OK && f.fname[0]; }
  bool isDirectory() { return f.fattrib & AM_DIR; }
  String fileName() { return f.fname; }
  size_t fileSize() { return (size_t)f.fsize; }
};

struct FSInfo {
  size_t totalBytes, usedBytes;
};
struct FatFSConfig {
  explicit FatFSConfig(bool);
};

struct FatDrive {
  File open(const char *p, const char *mode) { return File(p, *mode == 'w'); }
  bool exists(const char *p) { return fatfs::f_stat(p, nullptr) == fatfs::FR_OK; }
  bool remove(const char *p) { return fatfs::f_unlink(p) == fatfs::FR_OK; }
  bool rename(const char *a, const char *b) { return fatfs::f_rename(a, b) == fatfs::FR_OK; }
  bool mkdir(const char *p) { return fatfs::f_mkdir(p) == fatfs::FR_OK; }
  Dir openDir(const char *p) {
    Dir r;
    r.open_ = fatfs::f_opendir(&r.d, p) == fatfs::FR_OK;
    return r;
  }

  // Unused parts of storage.cpp.
  void setConfig(FatFSConfig);
  bool begin();
  void end();
  bool format();
  bool info(FSInfo &);
};
inline FatDrive FatFS;
