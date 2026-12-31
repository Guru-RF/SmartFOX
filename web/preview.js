// SmartFOX: audio files decoded in the browser, for "Play" on the Audio
// files page. A preview in this browser only: nothing here talks to the
// fox, and nothing here transmits. The three decoders follow the fox's own
// players, so that what is heard is what the fox would send as audio:
//   WAV    src/pwm.cpp (parseWAV, wavCheck): 16-bit mono PCM
//   RTTTL  src/audiodur.h (rtttlOpen, rtttlNext), src/rtttl.cpp
//   MOD    lib/micromod/src/micromod.c, mixed to mono as src/mod.cpp does
//
// The MOD player below is a port to JavaScript of Micromod, the ProTracker
// replay the fox itself uses:
//   Micromod, Copyright (c) 2016, Martin Cameron <mumart@gmail.com>.
//   All rights reserved. Redistribution and use in source and binary
//   forms, with or without modification, are permitted under the terms of
//   the BSD 3-clause licence in lib/micromod/licence.txt (THIRD-PARTY.md).
// It keeps the C code's integer widths (the fox is a 32-bit machine), and
// test/host/mod_preview_check.js compares its output, sample for sample,
// with the C library's.
var FoxAudio = (function () {
'use strict';

var MAX_SECONDS = 900;     // nothing longer is decoded into memory
var MOD_RATE = 22050;      // the fox's MOD_SAMPLE_RATE
var TONE_RATE = 32000;     // the fox's RTTTL_RATE: 32 samples a millisecond
var TONE_PEAK = 29491;     // RTTTL_PEAK: 0.9 of full scale
var TONE_FADE = 128;       // RTTTL_FADE: 4 ms at each end of a note
var QSINE = [];            // RTTTL_QSINE: a quarter of a sine wave
for (var qi = 0; qi <= 256; qi++) QSINE.push(Math.floor(32767 * Math.sin(Math.PI / 2 * qi / 256) + 0.5));
function toneSine(i) { // 1024 steps a cycle
  i &= 1023;
  var q = i & 255;
  switch (i >> 8) {
    case 0: return QSINE[q];
    case 1: return QSINE[256 - q];
    case 2: return -QSINE[q];
    default: return -QSINE[256 - q];
  }
}

function fail(msg) { var e = new Error(msg); e.foxAudio = true; throw e; }

function kindOf(name) {
  var low = String(name).toLowerCase();
  if (/\.wav$/.test(low)) return 'wav';
  if (/\.(rtttl|rtx)$/.test(low)) return 'rtttl';
  if (/\.mod$/.test(low)) return 'mod';
  return '';
}

// ------------------------------------------------------------------ WAV
function decodeWav(b) {
  var n = b.length, v = new DataView(b.buffer, b.byteOffset, n);
  function tag(at) { return String.fromCharCode(b[at], b[at + 1], b[at + 2], b[at + 3]); }
  if (n < 12 || tag(0) !== 'RIFF' || tag(8) !== 'WAVE') fail('not a WAV file the fox can read');
  // A chunk of an odd size is followed by a pad byte its size does not count.
  var at = 12, fmt = null, dataAt = -1, dataSize = 0, chunks = 0;
  while (at < n) {
    if (at + 8 > n || ++chunks > 64) fail('not a WAV file the fox can read');
    var id = tag(at), size = v.getUint32(at + 4, true);
    at += 8;
    if (id === 'fmt ') {
      if (size < 16 || at + 16 > n) fail('not a WAV file the fox can read');
      fmt = { channels: v.getUint16(at + 2, true), rate: v.getUint32(at + 4, true), bits: v.getUint16(at + 14, true) };
      at += size + (size & 1);
    } else if (id === 'data') {
      if (!fmt) fail('not a WAV file the fox can read');
      dataAt = at;
      dataSize = size;
      break;
    } else at += size + (size & 1);
  }
  if (dataAt < 0) fail('not a WAV file the fox can read');
  if (fmt.bits !== 16 || fmt.channels !== 1) fail('the fox plays 16-bit mono WAV only (this one: ' + fmt.bits + '-bit, ' + fmt.channels + ' channels)');
  if (fmt.rate < 4000 || fmt.rate > 48000) fail('sample rate outside 4000 to 48000 Hz');
  if (dataSize < 2 || dataAt >= n) fail('the WAV file holds no sound');
  // The data chunk may say more than the file holds: what is there is played.
  var have = Math.min(dataSize, n - dataAt), count = have >> 1;
  if (count < 1) fail('the WAV file holds no sound');
  if (count / fmt.rate > MAX_SECONDS) fail('longer than ' + MAX_SECONDS / 60 + ' minutes: too long to play here');
  var out = new Float32Array(count);
  for (var i = 0; i < count; i++) out[i] = v.getInt16(dataAt + i * 2, true) / 32768;
  return { rate: fmt.rate, samples: out };
}

// ---------------------------------------------------------------- RTTTL
var OCT4 = [262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494];
function noteFreq(base, sharp, octave) {
  var idx;
  switch (base) {
    case 'c': idx = sharp ? 1 : 0; break;
    case 'd': idx = sharp ? 3 : 2; break;
    case 'e': idx = 4; break;
    case 'f': idx = sharp ? 6 : 5; break;
    case 'g': idx = sharp ? 8 : 7; break;
    case 'a': idx = sharp ? 10 : 9; break;
    case 'b': idx = 11; break;
    default: return 0;
  }
  var f = OCT4[idx], shift = octave - 4;
  return shift >= 0 ? f << shift : f >> -shift;
}
function toInt(s) { // as the fox reads a number: leading digits, else 0
  var m = /^\s*([+-]?[0-9]+)/.exec(s);
  return m ? parseInt(m[1], 10) : 0;
}
// The notes of a tune, as the fox's player works them out: [{ms, hz}].
function rtttlNotes(text) {
  var all = String(text);
  if (!all.trim().length) fail('the tune file is empty');
  // A file may hold several tunes: each line with a header of its own is
  // one (src/audiodur.h, rtttlNextTune).
  var lines = all.split('\n'), tunes = [], cur = '', colons = 0;
  lines.forEach(function (line) {
    var n = line.split(':').length - 1;
    if (colons >= 2 && n >= 2) { tunes.push(cur); cur = ''; colons = 0; }
    cur += line + '\n';
    colons += n;
  });
  tunes.push(cur);
  var out = [];
  tunes.forEach(function (t) { if (t.trim().length) out = out.concat(rtttlTuneNotes(t)); });
  if (out.length > 4096) fail('too many notes to play here');
  return out;
}
function rtttlTuneNotes(text) {
  var s = String(text).trim();
  s = s.toLowerCase();
  var c1 = s.indexOf(':'), c2 = s.indexOf(':', c1 + 1);
  if (c1 < 0 || c2 < 0) fail('not an RTTTL tune (name:settings:notes)');
  var defaults = s.substring(c1 + 1, c2), notes = s.substring(c2 + 1);
  var defDur = 4, defOct = 6, bpm = 63, pos = 0;
  while (pos < defaults.length) {
    var eq = defaults.indexOf('=', pos), end = defaults.indexOf(',', pos);
    if (end < 0) end = defaults.length;
    if (eq > pos && eq < end) {
      var key = defaults.charAt(pos), val = toInt(defaults.substring(eq + 1, end));
      if (val > 9999) val = 9999;
      if (val > 0) {
        if (key === 'd') defDur = val;
        else if (key === 'o') defOct = val;
        else if (key === 'b') bpm = val;
      }
    }
    pos = end + 1;
  }
  var wholeMs = Math.floor(240000 / (bpm > 0 ? bpm : 63));
  var out = [], p = 0, len = notes.length;
  function ws() { while (p < len && ' \t\r\n'.indexOf(notes[p]) >= 0) p++; }
  function digit() { return p < len && notes[p] >= '0' && notes[p] <= '9'; }
  for (;;) {
    ws();
    if (p >= len) break;
    var dur = defDur;
    if (digit()) {
      dur = 0;
      while (digit()) { if (dur < 10000) dur = dur * 10 + (notes.charCodeAt(p) - 48); p++; }
      if (dur <= 0) dur = defDur;
    }
    ws();
    if (p >= len) break;
    var base = notes[p++], sharp = false, dotted = false, oct = defOct;
    if (notes[p] === '#') { sharp = true; p++; }
    if (notes[p] === '.') { dotted = true; p++; }
    if (digit()) { oct = notes.charCodeAt(p) - 48; p++; }
    if (notes[p] === '.') { dotted = true; p++; }
    ws();
    if (notes[p] === ',') p++;
    var ms = Math.floor(wholeMs / dur);
    if (dotted) ms = Math.floor(ms * 3 / 2);
    out.push({ ms: ms, hz: base === 'p' ? 0 : noteFreq(base, sharp, oct) });
    if (out.length > 4096) fail('too many notes to play here');
  }
  return out;
}
function decodeRtttl(b) {
  var text = '';
  for (var i = 0; i < b.length; i++) text += String.fromCharCode(b[i]);
  var notes = rtttlNotes(text), total = 0, sounding = 0;
  notes.forEach(function (n) { total += n.ms; if (n.hz > 0) sounding++; });
  if (!notes.length || total <= 0) fail('the tune has no notes');
  if (!sounding) fail('the tune has only pauses');
  if (total / 1000 > MAX_SECONDS) fail('longer than ' + MAX_SECONDS / 60 + ' minutes: too long to play here');
  // The fox's own samples (src/audiodur.h, 2.0.0-rc.18): each note a sine
  // wave of at most 0.9 of full scale that fades in and out over 4 ms,
  // 15/16 of the note sounding and 1/16 silent. The same integers as on
  // the fox, so the same samples.
  var out = new Float32Array(total * (TONE_RATE / 1000)), at = 0;
  notes.forEach(function (n) {
    var per = TONE_RATE / 1000, all = n.ms * per, tone = n.hz > 0 ? (n.ms - (n.ms >> 4)) * per : 0;
    var inc = Math.floor((n.hz * 4294967296 + TONE_RATE / 2) / TONE_RATE) >>> 0, phase = 0;
    var fade = Math.floor(tone / 2) < TONE_FADE ? Math.floor(tone / 2) : TONE_FADE;
    for (var i = 0; i < tone; i++) {
      var idx = phase >>> 22, frac = (phase >>> 10) & 0xFFF;
      var s0 = toneSine(idx), s1 = toneSine(idx + 1);
      var v = s0 + (((s1 - s0) * frac) >> 12);
      var k = i < fade ? i : (tone - i <= fade ? tone - i : -1), amp = TONE_PEAK;
      if (k >= 0 && fade > 0) amp = (TONE_PEAK * ((32767 - toneSine(256 + Math.floor(k * 512 / fade))) >> 1)) >> 15;
      out[at + i] = ((v * amp) >> 15) / 32768;
      phase = (phase + inc) >>> 0;
    }
    at += all;
  });
  return { rate: TONE_RATE, samples: out, notes: notes.length };
}

// ------------------------------------------------------------------ MOD
var FP_SHIFT = 14, FP_ONE = 16384, MAX_CHANNELS = 16;
var FINE_TUNING = [4340, 4308, 4277, 4247, 4216, 4186, 4156, 4126, 4096, 4067, 4037, 4008, 3979, 3951, 3922, 3894];
var ARP_TUNING = [4096, 3866, 3649, 3444, 3251, 3069, 2896, 2734, 2580, 2435, 2299, 2170, 2048, 1933, 1825, 1722];
var SINE = [0, 24, 49, 74, 97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253,
  255, 253, 250, 244, 235, 224, 212, 197, 180, 161, 141, 120, 97, 74, 49, 24];
function s8(x) { return x << 24 >> 24; }

function modChannels(d) {
  var n;
  switch ((s8(d[1082]) << 8) | s8(d[1083])) {
    case 0x4b2e: case 0x4b21: case 0x542e: case 0x5434: n = 4; break;
    case 0x484e: n = s8(d[1080]) - 48; break;
    case 0x4348: n = (s8(d[1080]) - 48) * 10 + (s8(d[1081]) - 48); break;
    default: n = 0;
  }
  return n > MAX_CHANNELS ? 0 : n;
}
function modPatterns(d) {
  var n = 0;
  for (var i = 0; i < 128; i++) { var e = d[952 + i] & 0x7F; if (e >= n) n = e + 1; }
  return n;
}
function u16(d, at) { return (d[at] << 8) | d[at + 1]; }
// The length the header says the file has (micromod_calculate_mod_file_len).
function modFileLen(d) {
  var ch = modChannels(d);
  if (ch <= 0) return -1;
  var len = 1084 + 4 * ch * 64 * modPatterns(d);
  for (var i = 1; i < 32; i++) len += u16(d, i * 30 + 12) * 2;
  return len;
}

// One module, set up to play (micromod_initialise). d: Uint8Array holding
// at least modFileLen(d) bytes.
function Mod(d, sampleRate, gainValue) {
  var numChannels = modChannels(d);
  var songLength = d[950] & 0x7F, restart = d[951] & 0x7F;
  if (restart >= songLength) restart = 0;
  var numPatterns = modPatterns(d);
  var inst = [{ volume: 0, fineTune: 0, loopStart: 0, loopLength: 0, data: 0 }];
  var off = 1084 + numPatterns * 64 * numChannels * 4, i;
  for (i = 1; i < 32; i++) {
    var sampleLength = u16(d, i * 30 + 12) * 2, ft = d[i * 30 + 14] & 0xF, vol = d[i * 30 + 15] & 0x7F;
    var loopStart = u16(d, i * 30 + 16) * 2, loopLength = u16(d, i * 30 + 18) * 2;
    if (loopStart + loopLength > sampleLength) {
      if ((loopStart >> 1) + loopLength <= sampleLength) loopStart = loopStart >> 1;
      else loopLength = sampleLength - loopStart;
    }
    if (loopLength < 4) { loopStart = sampleLength; loopLength = 0; }
    inst.push({ volume: vol > 64 ? 64 : vol, fineTune: ((ft & 7) - (ft & 8) + 8) & 0xFF,
      loopStart: (loopStart << FP_SHIFT) >>> 0, loopLength: (loopLength << FP_SHIFT) >>> 0, data: off });
    off += sampleLength;
  }
  var c2Rate = numChannels > 4 ? 8363 : 8287;
  var gain = gainValue;
  var tickLen = 0, tickOffset = 0, pattern = 0, breakPattern = 0, row = 0, nextRow = 0, tick = 0;
  var speed = 0, plCount = 0, plChannel = 0, randomSeed = 0;
  var chans = [];
  for (i = 0; i < numChannels; i++) chans.push({
    key: 0, nInst: 0, effect: 0, param: 0, period: 0, portaPeriod: 0, sampleOffset: 0, sampleIdx: 0, step: 0,
    volume: 0, panning: 0, fineTune: 0, ampl: 0, id: 0, instrument: 0, assigned: 0, portaSpeed: 0, plRow: 0, fxCount: 0,
    vibType: 0, vibPhase: 0, vibSpeed: 0, vibDepth: 0, tremType: 0, tremPhase: 0, tremSpeed: 0, tremDepth: 0,
    tremAdd: 0, vibAdd: 0, arpAdd: 0 });

  function setTempo(tempo) { tickLen = Math.floor(((sampleRate << 1) + (sampleRate >> 1)) / tempo); }
  function updateFrequency(c) {
    var period = c.period + c.vibAdd;
    period = (period * ARP_TUNING[c.arpAdd]) >> 11;
    period = (period >> 1) + (period & 1);
    if (period < 14) period = 6848;
    var freq = Math.floor(c2Rate * 428 / period);
    c.step = Math.floor(((freq * FP_ONE) % 4294967296) / sampleRate);
    var volume = c.volume + c.tremAdd;
    if (volume > 64) volume = 64;
    if (volume < 0) volume = 0;
    c.ampl = ((volume * gain) >> 5) & 0xFFFF;
  }
  function tonePortamento(c) {
    var source = c.period, dest = c.portaPeriod;
    if (source < dest) { source += c.portaSpeed; if (source > dest) source = dest; }
    else if (source > dest) { source -= c.portaSpeed; if (source < dest) source = dest; }
    c.period = source;
  }
  function volumeSlide(c, param) {
    var v = c.volume + (param >> 4) - (param & 0xF);
    c.volume = v < 0 ? 0 : v > 64 ? 64 : v;
  }
  function waveform(phase, type) {
    var a = 0;
    switch (type & 3) {
      case 0: a = SINE[phase & 0x1F]; if ((phase & 0x20) > 0) a = -a; break;
      case 1: a = 255 - (((phase + 0x20) & 0x3F) << 3); break;
      case 2: a = 255 - ((phase & 0x20) << 4); break;
      case 3: a = (randomSeed >> 20) - 255; randomSeed = (Math.imul(randomSeed, 65) + 17) & 0x1FFFFFFF; break;
    }
    return a;
  }
  function vibrato(c) { c.vibAdd = s8((waveform(c.vibPhase, c.vibType) * c.vibDepth) >> 7); }
  function tremolo(c) { c.tremAdd = s8((waveform(c.tremPhase, c.tremType) * c.tremDepth) >> 6); }
  function trigger(c) {
    var ins = c.nInst;
    if (ins > 0 && ins < 32) {
      c.assigned = ins;
      c.sampleOffset = 0;
      c.fineTune = inst[ins].fineTune;
      c.volume = inst[ins].volume;
      if (inst[ins].loopLength > 0 && c.instrument > 0) c.instrument = ins;
    }
    if (c.effect === 0x09) c.sampleOffset = (c.param & 0xFF) << 8;
    else if (c.effect === 0x15) c.fineTune = c.param;
    if (c.key > 0) {
      var period = (c.key * FINE_TUNING[c.fineTune & 0xF]) >> 11;
      c.portaPeriod = ((period >> 1) + (period & 1)) & 0xFFFF;
      if (c.effect !== 0x3 && c.effect !== 0x5) {
        c.instrument = c.assigned;
        c.period = c.portaPeriod;
        c.sampleIdx = (c.sampleOffset << FP_SHIFT) >>> 0;
        if (c.vibType < 4) c.vibPhase = 0;
        if (c.tremType < 4) c.tremPhase = 0;
      }
    }
  }
  function channelRow(c) {
    var effect = c.effect, param = c.param, v, period;
    c.vibAdd = c.tremAdd = c.arpAdd = c.fxCount = 0;
    if (!(effect === 0x1D && param > 0)) trigger(c);
    switch (effect) {
      case 0x3: if (param > 0) c.portaSpeed = param; break;
      case 0x4:
        if ((param & 0xF0) > 0) c.vibSpeed = param >> 4;
        if ((param & 0x0F) > 0) c.vibDepth = param & 0xF;
        vibrato(c);
        break;
      case 0x6: vibrato(c); break;
      case 0x7:
        if ((param & 0xF0) > 0) c.tremSpeed = param >> 4;
        if ((param & 0x0F) > 0) c.tremDepth = param & 0xF;
        tremolo(c);
        break;
      case 0x8: if (numChannels !== 4) c.panning = param < 128 ? param : 127; break;
      case 0xB: if (plCount < 0) { breakPattern = param; nextRow = 0; } break;
      case 0xC: c.volume = param > 64 ? 64 : param; break;
      case 0xD:
        if (plCount < 0) {
          if (breakPattern < 0) breakPattern = pattern + 1;
          nextRow = (param >> 4) * 10 + (param & 0xF);
          if (nextRow >= 64) nextRow = 0;
        }
        break;
      case 0xF:
        if (param > 0) { if (param < 32) tick = speed = param; else setTempo(param); }
        break;
      case 0x11: period = c.period - param; c.period = period < 0 ? 0 : period; break;
      case 0x12: period = c.period + param; c.period = period > 65535 ? 65535 : period; break;
      case 0x14: if (param < 8) c.vibType = param; break;
      case 0x16:
        if (param === 0) c.plRow = row & 0xFF;
        if (c.plRow < row && breakPattern < 0) {
          if (plCount < 0) { plCount = param; plChannel = c.id; }
          if (plChannel === c.id) {
            if (plCount === 0) c.plRow = (row + 1) & 0xFF;
            else nextRow = c.plRow;
            plCount--;
          }
        }
        break;
      case 0x17: if (param < 8) c.tremType = param; break;
      case 0x1A: v = c.volume + param; c.volume = v > 64 ? 64 : v; break;
      case 0x1B: v = c.volume - param; c.volume = v < 0 ? 0 : v; break;
      case 0x1C: if (param <= 0) c.volume = 0; break;
      case 0x1E: tick = speed + speed * param; break;
    }
    updateFrequency(c);
  }
  function channelTick(c) {
    var effect = c.effect, param = c.param, period;
    c.fxCount = (c.fxCount + 1) & 0xFF;
    switch (effect) {
      case 0x1: period = c.period - param; c.period = period < 0 ? 0 : period; break;
      case 0x2: period = c.period + param; c.period = period > 65535 ? 65535 : period; break;
      case 0x3: tonePortamento(c); break;
      case 0x4: c.vibPhase = (c.vibPhase + c.vibSpeed) & 0xFF; vibrato(c); break;
      case 0x5: tonePortamento(c); volumeSlide(c, param); break;
      case 0x6: c.vibPhase = (c.vibPhase + c.vibSpeed) & 0xFF; vibrato(c); volumeSlide(c, param); break;
      case 0x7: c.tremPhase = (c.tremPhase + c.tremSpeed) & 0xFF; tremolo(c); break;
      case 0xA: volumeSlide(c, param); break;
      case 0xE:
        if (c.fxCount > 2) c.fxCount = 0;
        if (c.fxCount === 0) c.arpAdd = 0;
        if (c.fxCount === 1) c.arpAdd = param >> 4;
        if (c.fxCount === 2) c.arpAdd = param & 0xF;
        break;
      case 0x19: if (c.fxCount >= param) { c.fxCount = 0; c.sampleIdx = 0; } break;
      case 0x1C: if (param === c.fxCount) c.volume = 0; break;
      case 0x1D: if (param === c.fxCount) trigger(c); break;
    }
    if (effect > 0) updateFrequency(c);
  }
  function sequenceRow() {
    var songEnd = 0, ci;
    if (nextRow < 0) { breakPattern = pattern + 1; nextRow = 0; }
    if (breakPattern >= 0) {
      if (breakPattern >= songLength) breakPattern = nextRow = 0;
      if (breakPattern <= pattern) songEnd = 1;
      pattern = breakPattern;
      for (ci = 0; ci < numChannels; ci++) chans[ci].plRow = 0;
      breakPattern = -1;
    }
    row = nextRow;
    nextRow = row + 1;
    if (nextRow >= 64) nextRow = -1;
    var po = 1084 + ((d[952 + pattern] & 0x7F) * 64 + row) * numChannels * 4;
    for (ci = 0; ci < numChannels; ci++) {
      var c = chans[ci];
      c.key = ((d[po] & 0xF) << 8) | d[po + 1];
      c.nInst = (d[po + 2] >> 4) | (d[po] & 0x10);
      var effect = d[po + 2] & 0xF, param = d[po + 3];
      po += 4;
      if (effect === 0xE) { effect = 0x10 | (param >> 4); param &= 0xF; }
      if (effect === 0 && param > 0) effect = 0xE;
      c.effect = effect;
      c.param = param;
      channelRow(c);
    }
    return songEnd;
  }
  function sequenceTick() {
    var songEnd = 0;
    if (--tick <= 0) { tick = speed; songEnd = sequenceRow(); }
    else for (var ci = 0; ci < numChannels; ci++) channelTick(chans[ci]);
    return songEnd;
  }
  // buf: Int16Array of stereo pairs, or null to skip.
  function resample(c, buf, offset, count) {
    var bi = offset << 1, be = (offset + count) << 1, sidx = c.sampleIdx, step = c.step;
    var ins = inst[c.instrument], llen = ins.loopLength, lep1 = ins.loopStart + llen, sd = ins.data;
    var ampl = buf ? c.ampl : 0;
    var lamp = ((ampl * (127 - c.panning)) >> 5) << 16 >> 16, ramp = ((ampl * c.panning) >> 5) << 16 >> 16;
    while (bi < be) {
      if (sidx >= lep1) {
        if (llen <= FP_ONE) { sidx = lep1; break; }
        while (sidx >= lep1) sidx -= llen;
      }
      var epos = (sidx + ((be - bi) >> 1) * step) % 4294967296;
      if (lamp || ramp) {
        if (epos > lep1) epos = lep1;
        if (lamp && ramp) {
          while (sidx < epos) {
            var a = s8(d[sd + Math.floor(sidx / FP_ONE)]);
            buf[bi++] += (a * lamp) >> 2;
            buf[bi++] += (a * ramp) >> 2;
            sidx += step;
          }
        } else {
          if (ramp) bi++;
          while (sidx < epos) {
            buf[bi] += s8(d[sd + Math.floor(sidx / FP_ONE)]) * ampl;
            bi += 2;
            sidx += step;
          }
          bi &= -2;
        }
      } else {
        bi = be;
        sidx = epos;
      }
    }
    c.sampleIdx = sidx;
  }
  function setPosition(pos) {
    if (pos >= songLength) pos = 0;
    breakPattern = pos;
    nextRow = 0;
    tick = 1;
    speed = 6;
    setTempo(125);
    plCount = plChannel = -1;
    randomSeed = 0xABCDEF;
    for (var ci = 0; ci < numChannels; ci++) {
      var c = chans[ci];
      c.id = ci;
      c.instrument = c.assigned = 0;
      c.volume = 0;
      c.panning = (ci & 3) === 0 || (ci & 3) === 3 ? 0 : 127;
    }
    sequenceTick();
    tickOffset = 0;
  }
  setPosition(0);

  // The song's length in samples (micromod_calculate_song_duration);
  // -1: no end within 'most' samples.
  this.duration = function (most) {
    var total = 0, end = 0;
    setPosition(0);
    while (!end) {
      total += tickLen;
      if (total > most) { setPosition(0); return -1; }
      end = sequenceTick();
    }
    setPosition(0);
    return total;
  };
  // The next 'count' stereo samples, added into buf (cleared by the caller).
  this.getAudio = function (buf, count) {
    var offset = 0;
    while (count > 0) {
      var remain = tickLen - tickOffset;
      if (remain > count) remain = count;
      for (var ci = 0; ci < numChannels; ci++) resample(chans[ci], buf, offset, remain);
      tickOffset += remain;
      if (tickOffset === tickLen) { sequenceTick(); tickOffset = 0; }
      offset += remain;
      count -= remain;
    }
  };
}

// Checks a MOD and sets it up; throws with the reason.
function openMod(b, gain) {
  if (b.length < 1084) fail('too small to be a MOD file');
  var len = modFileLen(b);
  if (len <= 0) fail('not a MOD file the fox can play');
  if (len > b.length) fail('this MOD file is cut short');
  var g = gain | 0;
  var mod = new Mod(b, MOD_RATE, g > 0 ? g : 32);
  var total = mod.duration(MAX_SECONDS * MOD_RATE);
  if (total < 0) fail('longer than ' + MAX_SECONDS / 60 + ' minutes: too long to play here');
  if (total <= 0) fail('the MOD file holds no song');
  return { mod: mod, total: total };
}
// A block of the fox's own output: 16-bit, both sides added and clipped.
function modBlock(mod, stereo, out, at, n) {
  stereo.fill(0, 0, n * 2);
  mod.getAudio(stereo, n);
  for (var i = 0; i < n; i++) {
    var m = stereo[i * 2] + stereo[i * 2 + 1];
    out[at + i] = m > 32767 ? 32767 : m < -32768 ? -32768 : m;
  }
}
// The whole song as the fox's 16-bit samples (tests; small files).
function modSamples(b, gain) {
  var o = openMod(b, gain), out = new Int16Array(o.total), stereo = new Int16Array(4096);
  for (var at = 0; at < o.total;) {
    var n = Math.min(2048, o.total - at);
    modBlock(o.mod, stereo, out, at, n);
    at += n;
  }
  return out;
}

// name, bytes (Uint8Array) -> Promise of {kind, rate, samples (Float32Array)}.
// opt.gain: the fox's MOD volume. opt.cancelled(): true ends a long decode
// (the promise then rejects with .cancelled). Long files are decoded in
// pieces, so the page stays usable meanwhile.
function decode(name, bytes, opt) {
  opt = opt || {};
  return new Promise(function (resolve, reject) {
    try {
      var kind = kindOf(name), r;
      if (!kind) fail('not a .wav, .rtttl, .rtx or .mod file');
      if (!bytes.length) fail('the file is empty');
      if (kind === 'wav') r = decodeWav(bytes);
      else if (kind === 'rtttl') r = decodeRtttl(bytes);
      if (r) { r.kind = kind; resolve(r); return; }
      var o = openMod(bytes, opt.gain), out = new Float32Array(o.total), stereo = new Int16Array(4096), tmp = new Int16Array(2048), at = 0;
      var piece = function () {
        try {
          if (opt.cancelled && opt.cancelled()) { var e = new Error('cancelled'); e.cancelled = true; reject(e); return; }
          var until = Math.min(o.total, at + MOD_RATE * 4);
          while (at < until) {
            var n = Math.min(2048, until - at);
            modBlock(o.mod, stereo, tmp, 0, n);
            for (var i = 0; i < n; i++) out[at + i] = tmp[i] / 32768;
            at += n;
          }
          if (at < o.total) setTimeout(piece, 0);
          else resolve({ kind: 'mod', rate: MOD_RATE, samples: out });
        } catch (e2) { reject(e2); }
      };
      piece();
    } catch (e) { reject(e); }
  });
}

return { decode: decode, kindOf: kindOf, modSamples: modSamples, rtttlNotes: rtttlNotes, decodeWav: decodeWav, decodeRtttl: decodeRtttl, MAX_SECONDS: MAX_SECONDS };
})();
if (typeof module !== 'undefined' && module.exports) module.exports = FoxAudio;
