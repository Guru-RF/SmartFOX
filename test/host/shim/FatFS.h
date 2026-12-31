// The drive, as far as the payload interpreter (src/payload.cpp) uses it on
// the host: a list of file names.
#pragma once
#include <Arduino.h>
#include <string>
#include <vector>
inline std::vector<std::string> shimDriveFiles;
struct Dir {
  size_t at = 0;
  bool started = false;
  bool next() {
    if (started)
      at++;
    started = true;
    return at < shimDriveFiles.size();
  }
  String fileName() { return String(shimDriveFiles[at].c_str()); }
};
struct ShimFatFS {
  Dir openDir(const char *) { return Dir(); }
};
inline ShimFatFS FatFS;
