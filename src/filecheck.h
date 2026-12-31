#pragma once
#include <Arduino.h>

// Checks on audio files before they are stored on the fox. Pure logic.

enum AudioKind { AUDIO_NONE, AUDIO_WAV, AUDIO_RTTTL, AUDIO_MOD };

static const uint32_t AUDIO_MAX_WAV = 1200000;
static const uint32_t AUDIO_MAX_MOD = 190000; // loaded into RAM as a whole
static const uint32_t AUDIO_MAX_RTTTL = 4096;
static const size_t AUDIO_HEAD_BYTES = 1084;  // enough to check any of them
static const uint32_t FS_RESERVE_BYTES = 16384; // kept free for config.txt and its backup

// File type by extension; AUDIO_NONE for anything else.
AudioKind audioKindOf(const String &name);
uint32_t audioMaxBytes(AudioKind k);

// A name the web interface may create, replace, read or delete: letters,
// digits, "_", "-" and one or more dots, 1 to 32 characters, an audio
// extension, no leading dot, none of the fox's own files.
bool audioNameOk(const String &name, String &why);

// "<name>.old", with <name> an audio file as above: the previous copy an
// upload puts aside while it is swapped in (storage.cpp). True: name is set.
bool audioOldCopy(const String &file, String &name);

// Checks the first bytes of a file (all of it when shorter than
// AUDIO_HEAD_BYTES) against its type. total = the full file size.
bool audioHeadOk(AudioKind k, const uint8_t *head, size_t n, uint32_t total, String &why);
