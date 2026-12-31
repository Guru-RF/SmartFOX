// Host tests only: what the tests can do to the MOD file reader
// (shim_audio/modfile.cpp), besides shimReadFailAt and shimBytesRead of
// FatFS.h.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>
inline bool shimModFileManyPieces = false; // the file lies in more pieces than the map holds
inline long shimModFileReads = 0;          // read calls, all files
inline long shimModFileFailRead = 0;       // > 0: this read call and every later one gives an error
inline long shimModFileShortAt = -1;       // >= 0: the drive gives no byte at or beyond this offset (short read, no error)
inline long shimModFileOpens = 0, shimModFileCloses = 0;
inline std::vector<uint32_t> *shimModFileSectorLog = nullptr; // sector numbers of the one-sector reads
inline std::function<void(uint32_t, uint32_t)> shimModFileOnRead; // after every read (offset, bytes)
