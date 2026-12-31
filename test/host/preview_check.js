// Host test (node, no browser): the audio decoders of the web page's
// preview (web/preview.js) against the fox's own players.
//   MOD    sample for sample against lib/micromod as src/mod.cpp mixes it
//          (mod_ref, built with the fox's 32-bit "long" and with the host's)
//   RTTTL  note for note against src/audiodur.h (rtttl_ref)
//   WAV    sample for sample against the file's own PCM
// usage: node preview_check.js <dir with mod_ref32 mod_ref64 rtttl_ref> <repo root>
'use strict';
const fs = require('fs'), path = require('path'), cp = require('child_process');
const [out, root] = process.argv.slice(2);
const A = require(path.join(root, 'web', 'preview.js'));
let checks = 0, failed = 0;
function check(ok, what) { checks++; if (!ok) { failed++; console.error('FAIL preview_check.js  ' + what); } }
function throws(fn, re, what) { let m = ''; try { fn(); } catch (e) { m = e.message; } check(re.test(m), what + ' (got: "' + m + '")'); }
function rms(a) { let s = 0; for (let i = 0; i < a.length; i++) s += a[i] * a[i]; return Math.sqrt(s / Math.max(1, a.length)); }

const tmp = fs.mkdtempSync(path.join(out, 'preview-'));
cp.execFileSync(path.join(out, 'mod_ref64'), ['dump', tmp]);
const data = path.join(root, 'data');
const mods = [path.join(tmp, 'demo.mod')].concat(fs.readdirSync(data).filter(f => /\.mod$/.test(f)).sort().map(f => path.join(data, f)));
let samples = 0;
for (const file of mods) {
  const bytes = new Uint8Array(fs.readFileSync(file));
  for (const gain of file.includes('demo.mod') ? [1, 32, 64, 128, 200, 256] : [32, 64, 128, 256]) {
    const mine = A.modSamples(bytes, gain);
    for (const ref of ['mod_ref32', 'mod_ref64']) {
      const raw = cp.execFileSync(path.join(out, ref), ['render', file, String(gain)], { maxBuffer: 1 << 28 });
      const want = new Int16Array(raw.buffer, raw.byteOffset, raw.length >> 1);
      let same = mine.length === want.length, at = -1;
      for (let i = 0; same && i < want.length; i++) if (mine[i] !== want[i]) { same = false; at = i; }
      check(same, path.basename(file) + ' gain ' + gain + ' against ' + ref + ': ' + mine.length + ' samples, reference ' + want.length + (at >= 0 ? ', first difference at ' + at : ''));
    }
    check(rms(mine) > 20, path.basename(file) + ' gain ' + gain + ': not silent');
    samples += mine.length;
  }
}
// what the fox's player refuses, the preview refuses, with the fox's words
const demoMod = new Uint8Array(fs.readFileSync(path.join(tmp, 'demo.mod')));
throws(() => A.modSamples(demoMod.slice(0, 1200), 32), /cut short/, 'a MOD cut short');
throws(() => A.modSamples(demoMod.slice(0, 900), 32), /too small/, 'a MOD of 900 bytes');
throws(() => A.modSamples(new Uint8Array(3000).fill(120), 32), /not a MOD file/, 'junk as a MOD');
// ... and by the same count (2.0.0-rc.20): a song that does not end within 15
// minutes, or never. mod_ref is the fox's own player library with the limit of
// src/mod.h.
const foxLimit = Number((/MOD_MAX_SECONDS = (\d+);/.exec(fs.readFileSync(path.join(root, 'src', 'mod.h'), 'utf8')) || [])[1]);
check(foxLimit === 900 && A.MAX_SECONDS === foxLimit, 'the longest song: ' + A.MAX_SECONDS + ' s here, ' + foxLimit + ' s on the fox');
for (const [name, plays] of [['loop-ends.mod', true], ['loop-fits.mod', true], ['loop-never.mod', false], ['loop-long.mod', false]]) {
  const file = path.join(tmp, name), bytes = new Uint8Array(fs.readFileSync(file));
  for (const ref of ['mod_ref32', 'mod_ref64']) {
    const r = cp.spawnSync(path.join(out, ref), ['render', file, '32'], { maxBuffer: 1 << 28 });
    if (plays) check(r.status === 0 && r.stdout.length > 0 && r.stdout.length === A.modSamples(bytes, 32).length * 2, name + ' against ' + ref + ': as long');
    else check(r.status === 4, name + ': ' + ref + ' does not play it (exit code ' + r.status + ')');
  }
  if (!plays) throws(() => A.modSamples(bytes, 32), /longer than 15 minutes/, name);
}

// RTTTL
const tunes = [path.join(tmp, 'demo.rtttl')].concat(fs.readdirSync(data).filter(f => /\.rtttl$/.test(f)).sort().map(f => path.join(data, f)));
const odd = ['x:d=4,o=5,b=100:c,8d#.,p,2a6,16b7.,g4,32p,e.5', 'y: d=8, o=6,b=200: c , d,e', 'z:b=9999999,d=0:c,1e,64g#', 'w:o=3:a,b,c4.',
  'one:d=4,o=5,b=120:c,e,\n g,2c6\ntwo:d=8,b=200:a,b\r\nthree:o=4:c,p,c', 'v:d=4:c1,d2,b9,a0'];
odd.forEach((t, i) => { const f = path.join(tmp, 'odd' + i + '.rtttl'); fs.writeFileSync(f, t); tunes.push(f); });
let notes = 0, toneSamples = 0;
for (const file of tunes) {
  const want = cp.execFileSync(path.join(out, 'rtttl_ref'), [file]).toString().trim().split('\n').filter(Boolean).map(l => l.split(' ').map(Number));
  const mine = A.rtttlNotes(fs.readFileSync(file, 'latin1'));
  let same = mine.length === want.length;
  for (let i = 0; same && i < want.length; i++) same = mine[i].ms === want[i][0] && mine[i].hz === want[i][1];
  check(same && want.length > 0, path.basename(file) + ': ' + mine.length + ' notes, reference ' + want.length);
  notes += mine.length;
  const r = A.decodeRtttl(new Uint8Array(fs.readFileSync(file)));
  const ms = want.reduce((s, n) => s + n[0], 0);
  check(r.rate === 32000 && r.samples.length === ms * 32 && rms(r.samples) > 0.05, path.basename(file) + ': ' + r.samples.length + ' samples for ' + ms + ' ms, sounding');
  // ... and they are the fox's own samples, one by one (2.0.0-rc.18)
  if (ms < 600000) {
    const ref = cp.execFileSync(path.join(out, 'rtttl_ref'), ['-s', file], { maxBuffer: 1 << 30 }).toString().trim().split('\n').map(Number);
    let diff = ref.length === r.samples.length ? 0 : -1, peak = 0;
    for (let i = 0; diff === 0 && i < ref.length; i++) { if (Math.round(r.samples[i] * 32768) !== ref[i]) diff = i + 1; if (Math.abs(ref[i]) > peak) peak = Math.abs(ref[i]); }
    check(diff === 0 && peak <= 29491, path.basename(file) + ': the ' + ref.length + ' samples of the fox\'s player, peak ' + peak + (diff ? ' (first difference at ' + diff + ')' : ''));
    toneSamples += ref.length;
  }
}
throws(() => A.decodeRtttl(new Uint8Array(Buffer.from('this is no tune'))), /not an RTTTL tune/, 'no tune');
throws(() => A.decodeRtttl(new Uint8Array(Buffer.from('  \n'))), /empty/, 'an empty tune');
throws(() => A.decodeRtttl(new Uint8Array(Buffer.from('n:d=4:p,p,p'))), /only pauses/, 'pauses only');

// WAV
function pcmOf(buf) { // the data chunk, found independently of preview.js
  const at = buf.indexOf('data', 12, 'latin1'), n = Math.min(buf.readUInt32LE(at + 4), buf.length - at - 8) >> 1, o = new Int16Array(n);
  for (let i = 0; i < n; i++) o[i] = buf.readInt16LE(at + 8 + i * 2);
  return o;
}
for (const file of [path.join(tmp, 'demo.wav'), path.join(data, 'sample.wav')]) {
  const buf = fs.readFileSync(file), want = pcmOf(buf), r = A.decodeWav(new Uint8Array(buf));
  let same = r.samples.length === want.length;
  for (let i = 0; same && i < want.length; i++) same = r.samples[i] === want[i] / 32768;
  check(same && want.length > 1000 && rms(r.samples) > 0.01, path.basename(file) + ': ' + r.samples.length + ' samples at ' + r.rate + ' Hz');
  samples += want.length;
}
{
  const buf = Buffer.from(fs.readFileSync(path.join(tmp, 'demo.wav')));
  throws(() => A.decodeWav(new Uint8Array(Buffer.alloc(3000, 120))), /not a WAV file/, 'junk as a WAV');
  const stereo = Buffer.from(buf); stereo.writeUInt16LE(2, 22);
  throws(() => A.decodeWav(new Uint8Array(stereo)), /16-bit mono/, 'a stereo WAV');
  const eight = Buffer.from(buf); eight.writeUInt16LE(8, 34);
  throws(() => A.decodeWav(new Uint8Array(eight)), /16-bit mono/, 'an 8-bit WAV');
  const fast = Buffer.from(buf); fast.writeUInt32LE(96000, 24);
  throws(() => A.decodeWav(new Uint8Array(fast)), /sample rate/, 'a 96 kHz WAV');
  throws(() => A.decodeWav(new Uint8Array(buf.subarray(0, 44))), /no sound/, 'a WAV without data');
  const cut = A.decodeWav(new Uint8Array(buf.subarray(0, 44 + 3000)));
  check(cut.samples.length === 1500, 'a WAV cut short plays what is there');
}
// The chunks of a WAV, as the fox walks them (src/pwm.cpp, 2.0.0-rc.20): one of
// an odd size is followed by a pad byte; a size that leads past the file's end
// or back into it is no WAV; neither is a file of nothing but chunks. The same
// files as in audio_tests.cpp, with the same outcome.
{
  const u32 = v => { const b = Buffer.alloc(4); b.writeUInt32LE(v >>> 0); return b; };
  const riff = chunks => { // [name, bytes, size it claims]
    const body = Buffer.concat(chunks.map(([id, b, says]) => Buffer.concat([Buffer.from(id), u32(says === undefined ? b.length : says), b, Buffer.alloc(b.length & 1)])));
    return new Uint8Array(Buffer.concat([Buffer.from('RIFF'), u32(body.length + 4), Buffer.from('WAVE'), body]));
  };
  const fmt = Buffer.alloc(16), sound = Buffer.alloc(1600), junk = Buffer.from('abcd');
  fmt.writeUInt16LE(1, 0); fmt.writeUInt16LE(1, 2); fmt.writeUInt32LE(8000, 4); fmt.writeUInt32LE(16000, 8); fmt.writeUInt16LE(2, 12); fmt.writeUInt16LE(16, 14);
  for (let i = 0; i < 800; i++) sound.writeInt16LE(1000 + i, i * 2);
  const good = (chunks, what) => {
    let r = { samples: [] }, m = '';
    try { r = A.decodeWav(riff(chunks)); } catch (e) { m = e.message; }
    let same = r.samples.length === 800;
    for (let i = 0; same && i < 800; i++) same = Math.round(r.samples[i] * 32768) === 1000 + i;
    check(same, 'a WAV with ' + what + ': its own sound (got: ' + (m || r.samples.length + ' samples') + ')');
  };
  const bad = (chunks, what) => throws(() => A.decodeWav(riff(chunks)), /not a WAV file/, 'a WAV with ' + what);
  for (let n = 0; n < 9; n++) {
    good([['LIST', Buffer.alloc(n, 105)], ['fmt ', fmt], ['fact', Buffer.alloc(n, 102)], ['data', sound]], 'chunks of ' + n + ' bytes');
    good([['fmt ', Buffer.concat([fmt, Buffer.alloc(n, 120)])], ['data', sound]], 'a format ' + n + ' bytes longer');
  }
  const many = Array(40).fill(['junk', Buffer.from('abc')]).concat([['fmt ', fmt], ['data', sound]]);
  good(many, '40 chunks before its sound');
  bad(Array(60).fill(['junk', Buffer.alloc(0)]).concat(many), '100 chunks before its sound');
  bad(Array(5000).fill(['junk', Buffer.alloc(0)]), 'nothing but chunks');
  for (const says of [0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFFF9, 0xFFFFFFF8, 0xFFFFFFF7, 0xFFFFFFF0, 0xFFFFFFE0, 0x80000000, 0x7FFFFFFF, 1000000]) {
    bad([['junk', junk, says], ['fmt ', fmt], ['data', sound]], 'a chunk that says ' + says);
    bad([['fmt ', fmt, says], ['data', sound]], 'a format that says ' + says);
    bad([['fmt ', fmt], ['junk', junk, says], ['data', sound]], 'a chunk before its sound that says ' + says);
  }
  for (let n = 0; n < 16; n++) bad([['fmt ', fmt.subarray(0, n)], ['data', sound]], 'a format of ' + n + ' bytes');
  bad([['data', sound], ['fmt ', fmt]], 'its sound before its format');
}
check(A.kindOf('A.WAV') === 'wav' && A.kindOf('x.rtx') === 'rtttl' && A.kindOf('x.Mod') === 'mod' && A.kindOf('config.txt') === '', 'kinds by name');
fs.rmSync(tmp, { recursive: true, force: true });
console.log('Browser preview decoders against the fox\'s players: ' + mods.length + ' MODs, ' + tunes.length + ' tunes (' + notes + ' notes, ' + toneSamples + ' samples), ' + samples + ' samples compared; ' + checks + ' checks, ' + failed + ' failed');
process.exit(failed ? 1 : 0);
