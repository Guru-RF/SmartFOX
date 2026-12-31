#pragma once
// Writing to the fox's drive from data that itself lives in the program
// flash (a const table): FatFs hands whole sectors of the caller's buffer
// straight to the flash programming routine, which runs with the flash's
// normal read access switched off and cannot read such a buffer. Everything
// written from a const table therefore goes through RAM, in pieces smaller
// than a sector.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const size_t RAM_COPY_PIECE = 256;

// f: anything with write(const uint8_t *, size_t) returning the count written.
template <class F> bool writeThroughRam(F &f, const uint8_t *data, size_t n) {
  uint8_t piece[RAM_COPY_PIECE];
  for (size_t at = 0; at < n;) {
    size_t want = n - at < RAM_COPY_PIECE ? n - at : RAM_COPY_PIECE;
    memcpy(piece, data + at, want);
    if ((size_t)f.write((const uint8_t *)piece, want) != want)
      return false;
    at += want;
  }
  return true;
}

// f: open for reading at its start, with read(uint8_t *, size_t) returning
// the count read. True: it holds exactly these n bytes.
template <class F> bool holdsExactly(F &f, const uint8_t *data, size_t n) {
  uint8_t piece[RAM_COPY_PIECE];
  for (size_t at = 0; at < n;) {
    size_t want = n - at < RAM_COPY_PIECE ? n - at : RAM_COPY_PIECE;
    if ((size_t)f.read(piece, want) != want || memcmp(piece, data + at, want) != 0)
      return false;
    at += want;
  }
  return f.read(piece, 1) <= 0;
}
