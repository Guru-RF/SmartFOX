// The web page's own script (web/app.js, as it is served) in a small model of
// a browser: the page's markup, a clock the test moves, a network that loses
// what the test tells it to, and a fox that answers as src/api.cpp does
// (2.0.0-rc.20). What it is about: after STOP nothing of this page keeps a
// transmission alive any more, whatever becomes of the request; only the page
// that was told "accepted" reports in for a test; a save names the settings it
// was made from, and what is typed while it is under way is not lost; the time
// left of "arm" is shown as the fox gives it.
//   node test/host/page_check.js [folder with index.html and app.js]
// (With a real browser, against the simulator: browser_*.js.)
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm');
const WEB = process.argv[2] || path.join(__dirname, '../../web');
const HTML = fs.readFileSync(path.join(WEB, 'index.html'), 'utf8'), SCRIPT = fs.readFileSync(path.join(WEB, 'app.js'), 'utf8');
let checks = 0, failed = 0, scene = '';
const check = (ok, what) => {
  checks++;
  if (!ok) { failed++; console.error('FAIL page_check.js [' + scene + '] ' + what); }
};

// --------------------------------------------------------------- the clock
let now, timers, timerId;
const addTimer = (fn, ms, every) => { timers.set(++timerId, { at: now + Math.max(ms || 0, 1), fn, every: every ? Math.max(ms || 0, 1) : 0, id: timerId }); return timerId; };
const settle = () => new Promise(r => setImmediate(r)); // everything that waits on a promise has run
async function pass(ms) {
  await settle();
  for (const end = now + ms; ;) {
    let next = null;
    for (const t of timers.values()) if (t.at <= end && (!next || t.at < next.at || (t.at === next.at && t.id < next.id))) next = t;
    if (!next) { now = end; return; }
    now = next.at;
    if (next.every) next.at += next.every; else timers.delete(next.id);
    next.fn();
    await settle();
  }
}

// ------------------------------------------------- the page: a little of DOM
const VOID = { meta: 1, link: 1, input: 1, br: 1 };
class El {
  constructor(tag) {
    this.tagName = tag.toUpperCase(); this.attrs = {}; this.kids = []; this.parentNode = null; this.on = {}; this.style = {};
    this.hidden = this.disabled = this.checked = this.inert = false; this._value = ''; this.selectedIndex = -1; this.files = [];
    this.dataset = new Proxy({}, { get: (o, k) => this.attrs['data-' + String(k)], set: (o, k, v) => { this.attrs['data-' + String(k)] = String(v); return true; } });
    const list = () => (this.attrs.class || '').split(/\s+/).filter(Boolean), put = l => { this.attrs.class = l.join(' '); };
    this.classList = { contains: c => list().includes(c), add: c => { if (!list().includes(c)) put(list().concat(c)); }, remove: c => put(list().filter(x => x !== c)),
      toggle: (c, on) => { this.classList[(on === undefined ? !list().includes(c) : on) ? 'add' : 'remove'](c); } };
  }
  get id() { return this.attrs.id || ''; } set id(v) { this.attrs.id = v; }
  get className() { return this.attrs.class || ''; } set className(v) { this.attrs.class = String(v); }
  get children() { return this.kids.filter(k => k instanceof El); }
  get firstChild() { return this.kids[0] || null; }
  get lastChild() { return this.kids[this.kids.length - 1] || null; }
  get textContent() { return this.kids.map(k => (k instanceof El ? k.textContent : k)).join(''); }
  set textContent(t) { this.kids.forEach(k => { if (k instanceof El) k.parentNode = null; }); this.kids = String(t) ? [String(t)] : []; }
  appendChild(k) { if (k.parentNode) k.parentNode.removeChild(k); this.kids.push(k); k.parentNode = this; if (this.tagName === 'SELECT' && this.selectedIndex < 0 && this.options.length) this.selectedIndex = 0; return k; }
  removeChild(k) { this.kids.splice(this.kids.indexOf(k), 1); if (k instanceof El) k.parentNode = null; return k; }
  insertBefore(k, b) { this.appendChild(k); if (b) { this.kids.pop(); this.kids.splice(this.kids.indexOf(b), 0, k); } return k; }
  get tBodies() { return this.all().filter(e => e.tagName === 'TBODY'); }
  get options() { return this.all().filter(e => e.tagName === 'OPTION'); }
  get selectedOptions() { const o = this.options[this.selectedIndex]; return o ? [o] : []; }
  get value() {
    if (this.tagName !== 'SELECT') return this._value;
    const o = this.options[this.selectedIndex];
    return o ? o._value : '';
  }
  set value(v) { if (this.tagName === 'SELECT') this.selectedIndex = this.options.findIndex(o => o._value === String(v)); else this._value = v == null ? '' : String(v); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; }
  removeAttribute(k) { delete this.attrs[k]; }
  addEventListener(type, fn) { (this.on[type] = this.on[type] || []).push(fn); }
  fire(type, more) { const e = Object.assign({ type, target: this, preventDefault() {}, stopPropagation() {} }, more); (this.on[type] || []).forEach(f => f.call(this, e)); }
  click() { if (!this.disabled) this.fire('click'); }
  focus() {} blur() {} scrollIntoView() {}
  contains(e) { for (; e; e = e.parentNode) if (e === this) return true; return false; }
  all() { const out = []; const walk = e => e.children.forEach(k => { out.push(k); walk(k); }); walk(this); return out; }
  is(sel) {
    const parts = sel.match(/^[a-z][a-z0-9]*|#[\w-]+|\.[\w-]+|\[[^\]]+\]/gi);
    if (!parts || parts.join('') !== sel) throw new Error('selector ' + sel);
    return parts.every(p => {
      if (p[0] === '#') return this.id === p.slice(1);
      if (p[0] === '.') return this.classList.contains(p.slice(1));
      if (p[0] !== '[') return this.tagName === p.toUpperCase();
      const m = /^\[([\w-]+)(?:="(.*)")?\]$/.exec(p);
      return m[1] in this.attrs && (m[2] === undefined || this.attrs[m[1]] === m[2]);
    });
  }
  querySelectorAll(sel) {
    const chains = sel.split(',').map(s => s.trim().split(/\s+/));
    return this.all().filter(e => chains.some(c => {
      if (!e.is(c[c.length - 1])) return false;
      let i = c.length - 2;
      for (let p = e.parentNode; p && i >= 0; p = p.parentNode) if (p.is(c[i])) i--;
      return i < 0;
    }));
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
}
const plain = t => t.replace(/&amp;/g, '&').replace(/&lt;/g, '<').replace(/&gt;/g, '>');
function parse(html) {
  const root = new El('#document');
  let at = root;
  for (const m of html.matchAll(/<!--[^]*?-->|<!doctype[^>]*>|<(\/?)([a-z][a-z0-9]*)((?:\s+[\w-]+(?:="[^"]*")?)*)\s*\/?>|([^<]+)/gi)) {
    if (m[4] !== undefined) { at.kids.push(plain(m[4])); continue; }
    if (!m[2]) continue;
    if (m[1]) { while (at.tagName !== m[2].toUpperCase()) at = at.parentNode; at = at.parentNode; continue; }
    const e = new El(m[2]);
    for (const a of m[3].matchAll(/([\w-]+)(?:="([^"]*)")?/g)) e.attrs[a[1]] = plain(a[2] || '');
    for (const b of ['hidden', 'disabled', 'checked']) e[b] = b in e.attrs;
    e._value = e.attrs.value || '';
    at.appendChild(e);
    if (!VOID[m[2].toLowerCase()]) at = e;
  }
  return root;
}

// ---------------------------------------------------------------- the fox
const sumOf = t => { let h = 2166136261; for (const b of Buffer.from(t)) { h ^= b; h = Math.imul(h, 16777619) >>> 0; } return h.toString(16).padStart(8, '0'); };
const NUMBERS = 'freqCycleSec cwWPM cwVolume modVolume idIntervalMin ardfSlot ardfCycleMin batLowVolts batCutoffVolts'.split(' ');
class Fox {
  constructor() {
    this.token = 'session-1'; this.seq = 7; this.test = null; this.end = ''; this.more = {}; this.keeps = 0; this.refused = 0;
    this.passMs = 60000; // how long what it sends takes
    this.totalMs = 0; // how long it says one pass of a payload takes
    this.wrong = () => []; // what it finds wrong with settings (their text)
    this.file = 'txEnable: true\nfmFreq: "145.450"\nfmFreqList: ""\nfmOffset: "30000"\ntxOffsetHz: "-520"\nfreqCycleSec: 0\ncwWPM: 24\ncwFreq: "750"\ncwVolume: 100\nmodVolume: 32\n' +
      'cwMessage1: "MOE"\ncwMessage2: ""\ncwMessage3: ""\nidCallsign: "ON0FOX"\nidIntervalMin: 10\nardfSlot: 2\nardfCycleMin: 5\nrunWindow: ""\ncurrentTime: ""\nbatLowVolts: 3.5\nbatCutoffVolts: 3\n' +
      'sleepBetweenSlots: true\nusbDisk: "auto"\npayload: |\n  signal\n  wait 30\n';
  }
  cfg(text) {
    // A file from 1.x has no txEnable, txOffsetHz or usbDisk.
    const c = { payload: '', txEnable: true, txOffsetHz: '-520', usbDisk: 'auto' }, [head, body] = text.split('payload: |\n');
    head.split('\n').filter(l => l && !l.startsWith('#')).forEach(l => { const i = l.indexOf(': '), k = l.slice(0, i), v = l.slice(i + 2); c[k] = v === 'true' || v === 'false' ? v === 'true' : NUMBERS.includes(k) ? Number(v) : v.replace(/^"|"$/g, ''); });
    c.payload = (body || '').split('\n').filter(Boolean).map(l => l.trim()).join('\n') + '\n';
    return c;
  }
  look() { // the gate, at any moment
    if (this.test && now - this.test.heard >= 5000) this.over('the web page no longer reported in', this.test.heard + 5000);
    if (this.test && now >= this.test.from + this.passMs) this.over('finished', this.test.from + this.passMs);
  }
  over(why, at) { this.ended = { at, run: this.test.run }; this.test = null; this.end = why; }
  answer(method, url, token, body) {
    this.look();
    const u = new URL(url, 'http://10.73.80.1'), p = u.pathname, f = new URLSearchParams(body || ''), t = this.test;
    const no = (status, error) => ({ status, j: { ok: false, error } });
    if (method === 'GET') {
      if (p === '/api/state') return { status: 200, j: Object.assign({ v: '2.0.0-rc.20', chip: 'E660000000000000', serial: 'SFX-00001', band: '2m', bandForced: false, bandStrap: false, up: 100 + Math.round((now - T0) / 1000),
        bat: 3.9, temp: 21, heap: 150000, storage: 'fox', epoch: Math.floor(now / 1000), inSchedule: true, bootIssues: [], restartNeeded: false, token: this.token, txEnable: true, freq: '145.450', txFreq: '145.4500', call: 'ON0FOX',
        rf: t ? 'test' : 'usb', rfText: t ? 'RF test' : 'held off: a computer is connected', rfOn: !!t, benchLeft: 0, busy: !!t, test: t ? t.kind : '', testRf: !!t, rfCap: true, rfManual: false, rfSeq: this.seq, rfRun: t ? t.run : 0, rfKeep: 5,
        rfPass: 60, rfEnd: this.end, rfOff: true, rfLast: null, payloadSum: '', tx: null }, this.more) };
      if (p === '/api/config' && Buffer.byteLength(this.file) > 8192) return no(413, 'config.txt is larger than 8 KB');
      if (p === '/api/config') return { status: 200, j: { cfg: this.cfg(this.file), issues: [], rev: sumOf(this.file) } };
      if (p === '/api/test/choices') return { status: 200, j: { call: 'ON0FOX', msgs: ['MOE', '', ''], items: [{ src: 'active', group: 'active', title: 'The payload', rf: true }] } };
      if (p === '/api/presets') return { status: 200, j: { items: [{ id: 'hunt', title: 'Hunt A', builtin: true }], stored: true } };
      if (p === '/api/files') return { status: 200, j: { files: [{ name: 'demo.wav', size: 1000 }], total: 1500000, used: 1000 } };
      return { status: 200, j: {} };
    }
    if (token !== this.token) return no(403, 'this page is from before the fox restarted: reload it');
    if (p === '/api/test') {
      if (t) return no(409, 'a test is running already');
      if (f.get('rf') !== '1' || +f.get('seq') !== this.seq) return no(409, 'this page is out of date');
      this.test = { run: this.seq++, kind: f.get('kind'), from: now, heard: now, key: (0x1000000 + this.seq * 7919).toString(16).padStart(16, 'a') };
      return { status: 200, j: { ok: true, key: this.test.key } };
    }
    if (p === '/api/test/keep') {
      const mine = t && +f.get('run') === t.run && f.get('key') === t.key;
      if (!mine) { this.refused++; return no(409, 'nothing is kept alive'); }
      this.keeps++; t.heard = now;
      return { status: 200, j: { ok: true } };
    }
    if (p === '/api/test/stop') { if (t) this.over('stopped', now); return { status: 200, j: { ok: true } }; }
    if (p === '/api/config') {
      if (u.searchParams.get('rev') !== sumOf(this.file)) return no(409, 'the settings on the fox were changed after this page read them (in another window), so nothing was written. "Discard changes" shows what the fox has now');
      if (this.wrong(body).length) return { status: 422, j: { ok: false, saved: false, cfg: this.cfg(body), issues: this.wrong(body), plan: { steps: [], totalMs: 0 } } };
      this.file = body;
      return { status: 200, j: { ok: true, saved: true, cfg: this.cfg(body), issues: [], plan: { steps: [], totalMs: 0 }, rev: sumOf(body) } };
    }
    if (p === '/api/config/payload') { // a sample or a saved payload becomes the payload of the fox
      const [head] = this.file.split('payload: |\n');
      if (f.get('src') !== 'sample:hunt' || f.get('base') !== sumOf(this.cfg(this.file).payload.trim())) return no(409, 'the payload saved on the fox was changed by another page or on the drive: reload, then choose again');
      this.file = head + 'payload: |\n  cwmsg2\n  wait 9\n';
      return { status: 200, j: { ok: true, saved: true, cfg: this.cfg(this.file), issues: [], plan: { steps: [], totalMs: 0 }, rev: sumOf(this.file) } };
    }
    if (p === '/api/config/validate') return { status: 200, j: { ok: !this.wrong(body).length, saved: false, cfg: this.cfg(body), issues: this.wrong(body), plan: { steps: [], totalMs: this.totalMs } } };
    return { status: 200, j: { ok: true } };
  }
}

// ------------------------------------------------------------- one browser tab
class Page {
  // how(path): what becomes of a request. undefined: answered after 20 ms.
  // 'lost': never gets to the fox. 'unanswered': the fox gets it, its answer
  // is lost. 'refused': no connection, at once. A number: ms until it arrives.
  constructor(fox, opt = {}) {
    this.fox = fox; this.log = []; this.how = opt.how || (() => undefined);
    this.document = parse(HTML);
    const page = this, doc = this.document;
    doc.body = doc.querySelector('body'); doc.activeElement = doc.body; doc.title = '';
    doc.getElementById = id => doc.byId[id] || null;
    doc.byId = {}; doc.all().forEach(e => { if (e.id) doc.byId[e.id] = e; });
    doc.createElement = t => new El(t); doc.contains = () => true;
    const fetch = who => (url, o = {}) => new Promise((yes, no) => {
      const p = String(url).replace(/^https?:\/\/[^/]+/, ''), entry = { at: now, who, method: o.method || 'GET', path: p.replace(/\?.*/, ''), url: p, body: o.body, got: false };
      page.log.push(entry);
      const fate = page.how(entry.path, entry), stop = () => no(Object.assign(new Error('aborted'), { name: 'AbortError' }));
      if (o.signal) { if (o.signal.aborted) return stop(); o.signal.addEventListener('abort', stop); }
      if (fate === 'refused') { addTimer(() => no(new TypeError('Failed to fetch')), 1); return; }
      if (fate === 'lost') return;
      addTimer(() => {
        entry.got = true;
        const r = page.fox.answer(entry.method, p, (o.headers || {})['X-Fox-Token'], o.body);
        if (fate !== 'unanswered') addTimer(() => yes({ status: r.status, text: () => Promise.resolve(JSON.stringify(r.j)) }), 10);
      }, typeof fate === 'number' ? fate : 10);
    });
    // Its own timers, so that closing the page (or ending a worker) ends them.
    const clock = mine => ({ setTimeout: (f, ms) => { const t = addTimer(f, ms); mine.add(t); return t; }, setInterval: (f, ms) => { const t = addTimer(f, ms, true); mine.add(t); return t; },
      clearTimeout: t => timers.delete(t), clearInterval: t => timers.delete(t) });
    const blobs = {};
    class Clock extends Date { constructor(...a) { super(...(a.length ? a : [now])); } static now() { return now; } }
    this.timers = new Set();
    this.workers = [];
    class Worker {
      constructor(url) {
        if (opt.noWorker) throw new Error('no workers here');
        const w = this, mine = w.timers = new Set();
        w.box = vm.createContext(Object.assign({ fetch: fetch('worker'), AbortController, postMessage: d => { if (!w.dead) addTimer(() => { if (!w.dead && w.onmessage) w.onmessage({ data: d }); }, 1); } }, clock(mine)));
        vm.runInContext(blobs[url], w.box);
        page.workers.push(w);
      }
      postMessage(d) { const w = this, data = JSON.parse(JSON.stringify(d)); addTimer(() => { if (!w.dead) w.box.onmessage({ data }); }, 1); }
      terminate() { this.dead = true; this.timers.forEach(t => timers.delete(t)); }
    }
    this.box = vm.createContext(Object.assign({ document: doc, console, fetch: fetch('page'), AbortController, TextEncoder, Date: Clock, Worker, location: { origin: 'http://10.73.80.1' },
      Blob: class { constructor(p) { this.text = p.join(''); } }, URL: { createObjectURL: b => { const u = 'blob:' + Object.keys(blobs).length; blobs[u] = b.text; return u; }, revokeObjectURL: u => { delete blobs[u]; } },
      sessionStorage: { getItem: () => null, setItem() {} }, addEventListener() {} }, clock(this.timers)));
    this.box.window = this.box;
    vm.runInContext(SCRIPT, this.box, { filename: 'app.js' });
  }
  $(id) { return this.document.byId[id]; }
  text(id) { return this.$(id).textContent; }
  close() { this.workers.forEach(w => w.terminate()); this.timers.forEach(t => timers.delete(t)); }
  sent(path, from = 0, to = Infinity) { return this.log.filter(e => e.method === 'POST' && e.path === path && e.at >= from && e.at < to); }
  type(id, v) { this.$(id).value = v; this.$('form').fire('input'); }
}
let T0;
async function open(what, fox, opt) {
  scene = what;
  const p = new Page(fox, opt);
  await pass(500);
  p.$('antOk').click();
  await pass(100);
  return p;
}
const fresh = () => { now = T0 = Date.UTC(2026, 7, 1, 12); timers = new Map(); timerId = 0; };
const startButton = p => p.document.querySelectorAll('[data-rftest]').find(b => b.dataset.rftest === 'id');

(async () => {
  // ---- STOP: whatever becomes of the request, this page keeps nothing alive
  const fates = { 'arrives': () => undefined, 'is lost, three times': e => (e === '/api/test/stop' ? 'lost' : undefined), 'has no connection': e => (e === '/api/test/stop' ? 'refused' : undefined),
    'gets there, its answer is lost': e => (e === '/api/test/stop' ? 'unanswered' : undefined), 'takes 9 s to get there': e => (e === '/api/test/stop' ? 9000 : undefined) };
  for (const [fate, how] of Object.entries(fates))
    for (const noWorker of [false, true])
      for (const button of ['rfStop', 'payRfStop', 'fileRfStop'])
        for (const phase of [0, 5, 995]) { // where in the second between two reports
          fresh();
          const fox = new Fox(), p = await open('STOP ' + fate + (noWorker ? ', no worker' : '') + ', ' + button + ', +' + phase, fox, { how, noWorker });
          check(!startButton(p).disabled, 'the callsign can be sent');
          startButton(p).click();
          await pass(12000 + phase);
          check(fox.test && fox.keeps >= 11 && fox.refused === 0, 'a test of 60 s is kept alive (' + fox.keeps + ' reports)');
          check(!p.$(button).disabled, 'STOP can be pressed');
          const at = now;
          p.$(button).click();
          await pass(1);
          const last = Math.max(...p.sent('/api/test/keep').map(e => e.at));
          await pass(30000);
          check(p.sent('/api/test/keep', at + 1).length === 0, 'no report is sent after STOP (' + p.sent('/api/test/keep', at + 1).length + ' were)');
          check(p.workers.every(w => w.dead), 'its worker has ended');
          check(!fox.test && fox.ended.at <= at + 5010, 'the fox has ended the test ' + (fox.ended ? fox.ended.at - at : '-') + ' ms after STOP');
          if (fate === 'arrives' || fate === 'gets there, its answer is lost') check(fox.ended.at <= at + 11 && fox.end === 'stopped', 'at once, by the STOP');
          else check(fox.end === 'the web page no longer reported in' && fox.ended.at <= last + 5010, 'by itself');
          const said = p.text('rfMsg');
          if (fate === 'arrives') check(!/STOP/.test(said) && /Last RF test: stopped/.test(said) && p.sent('/api/test/stop').length === 1, 'and says so: ' + said);
          else check(/STOP DID NOT REACH THE FOX/.test(said) && /ends by itself within 5 s/.test(said) && p.sent('/api/test/stop').length === 3, 'tried three times, and says so: ' + said);
          p.close();
        }

  // The connection comes and goes: the first STOP is lost, the second arrives.
  fresh();
  let lost = 1, fox = new Fox(), p = await open('the first STOP is lost', fox, { how: e => (e === '/api/test/stop' && lost-- > 0 ? 'lost' : undefined) });
  startButton(p).click();
  await pass(8000);
  let at = now;
  p.$('rfStop').click();
  await pass(100);
  check(/STOP was pressed, and this page no longer keeps a test alive/.test(p.text('rfMsg')) && !/was not started from this page/.test(p.text('rfMsg')), 'said meanwhile: ' + p.text('rfMsg'));
  await pass(6000);
  check(fox.end === 'stopped' && fox.ended.at > at + 2500 && fox.ended.at < at + 3000, 'the repeated one ends it');
  check(p.sent('/api/test/keep', at + 1).length === 0 && p.sent('/api/test/stop').length === 2 && !/STOP/.test(p.text('rfMsg')), 'then nothing more is sent');
  // and this page can start another one, which it does keep alive
  startButton(p).click();
  await pass(9000);
  check(fox.test && fox.keeps >= 14 && /Started from this page/.test(p.text('rfMsg')), 'the next test is this page\'s again');
  p.close();

  // STOP while the fox's "accepted" is still on its way.
  for (const slow of [200, 3000]) {
    fresh();
    fox = new Fox();
    p = await open('STOP before "accepted", ' + slow + ' ms', fox, { how: e => (e === '/api/test' ? slow : undefined) });
    startButton(p).click();
    await pass(100);
    at = now;
    p.$('rfStop').disabled = false; // (from a status in between)
    p.$('rfStop').click();
    await pass(12000);
    check(p.sent('/api/test/keep').length === 0, 'never reports in for it');
    check(!fox.test && fox.end === 'stopped' && p.sent('/api/test/stop').length === 2, 'and tells the fox once more: ' + fox.end);
    p.close();
  }

  // ---- only the page that was told "accepted" reports in
  fresh();
  fox = new Fox();
  const a = await open('two pages', fox), b = await open('two pages', fox);
  startButton(a).click();
  await pass(7000);
  check(a.sent('/api/test/keep').length >= 6 && b.sent('/api/test/keep').length === 0 && fox.refused === 0, 'one page starts it, one page reports in');
  check(a.sent('/api/test/keep').every(e => e.body === 'run=7&key=' + fox.test.key), 'with the number and the key of its test');
  check(b.log.every(e => !String(e.body).includes(fox.test.key)) && /was not started from this page/.test(b.text('rfMsg')), 'the other does not have the key: ' + b.text('rfMsg'));
  a.close(); // closed, or its computer is gone
  at = now;
  await pass(6000);
  check(!fox.test && fox.ended.at - at <= 5000 && b.sent('/api/test/keep').length === 0, 'and with that page the test ends');
  b.close();

  // ---- a failed read is visible until the retry fills Setup from the old file
  for (const failure of ['oversize', 'refused', 'unanswered']) {
    fresh();
    fox = new Fox();
    if (failure === 'oversize') fox.file = '#'.repeat(8193);
    p = await open('settings read ' + failure, fox, { how: e => e === '/api/config' && failure !== 'oversize' ? failure : undefined });
    p.document.querySelector('[data-tab="setup"]').click();
    if (failure === 'unanswered') await pass(4000);
    const msg = p.$('configError');
    check(msg && !msg.hidden && /could not read.*settings/i.test(msg.textContent), 'settings read failure shown');
    if (failure === 'oversize') check(msg && /8 KB/.test(msg.textContent), 'the reason from the fox is shown');
    fox.file = fs.readFileSync(path.join(__dirname, 'fixtures/config-v1.2.3-2m.txt'), 'utf8');
    p.how = () => undefined;
    await pass(2500);
    check(msg && msg.hidden, 'the read error clears on recovery');
    check(p.$('txEnable').checked && p.$('fmFreq').value === '145.450' && p.$('idCallsign').value === 'ON6URE' && /homing 8/.test(p.$('payload').value), 'v1.2.3 settings fill the form');
    p.type('cwWPM', '18');
    await pass(500);
    p.$('save').click();
    await pass(500);
    check(/cwWPM: 18/.test(fox.file) && p.$('savebar').hidden, 'the first save uses the legacy revision');
    p.close();
  }

  // ---- a save names the settings it was made from
  fresh();
  fox = new Fox();
  const one = await open('two pages save', fox), two = await open('two pages save', fox);
  one.$('txEnable').checked = false;
  one.$('form').fire('change');
  two.type('cwMessage1', 'MOI');
  await pass(1000);
  one.$('save').click();
  await pass(1000);
  check(/txEnable: false/.test(fox.file) && one.$('savebar').hidden, 'one page switches transmitting off');
  const kept = fox.file;
  two.$('save').click();
  await pass(1000);
  check(fox.file === kept, 'a form from before that does not switch it on again');
  check(/Not saved. the settings on the fox were changed after this page read them/.test(two.text('saveMsg')) && two.$('cwMessage1').value === 'MOI' && !two.$('savebar').hidden, 'it says why, and what was typed is still there: ' + two.text('saveMsg'));
  two.$('save').click();
  await pass(1000);
  check(fox.file === kept, 'pressing it again does not help either');
  two.$('revert').click();
  await pass(500);
  check(two.$('txEnable').checked === false && two.$('cwMessage1').value === 'MOE' && two.$('savebar').hidden, '"Discard changes" shows what the fox has');
  two.type('cwMessage1', 'MOI');
  await pass(1000);
  two.$('save').click();
  await pass(1000);
  check(/txEnable: false/.test(fox.file) && /cwMessage1: "MOI"/.test(fox.file), 'from there both changes hold');
  // two saves of one page, with nothing in between
  two.type('cwMessage1', 'MOS');
  await pass(1000);
  two.$('save').click();
  await pass(1000);
  check(/cwMessage1: "MOS"/.test(fox.file) && two.$('savebar').hidden, 'its own second save goes through');
  // choosing a payload in Setup is a save too, and tells the page the revision
  // it made: the next save of this page is not refused for it
  two.document.querySelector('[data-tab="setup"]').click();
  await pass(500);
  two.$('fpSel').value = 'sample:hunt';
  two.$('fpSel').fire('change');
  two.$('fpApply').click();
  await pass(1000);
  check(/cwmsg2/.test(fox.file) && /cwMessage1: "MOS"/.test(fox.file), 'a payload chosen in Setup is saved: ' + two.text('fpMsg'));
  two.type('cwMessage1', 'MOT');
  await pass(1000);
  two.$('save').click();
  await pass(1000);
  check(/cwMessage1: "MOT"/.test(fox.file) && /cwmsg2/.test(fox.file) && two.$('savebar').hidden, 'the save after it goes through, with that payload: ' + two.text('saveMsg'));
  // the fox does not answer: not known, nothing typed is lost
  two.how = e => (e === '/api/config' ? 'refused' : undefined);
  two.type('cwMessage1', 'MOH');
  await pass(1000);
  two.$('save').click();
  await pass(1000);
  check(/does not know whether this was saved/.test(two.text('saveMsg')) && two.$('cwMessage1').value === 'MOH' && !two.$('save').disabled, 'no answer: ' + two.text('saveMsg'));
  one.close();
  two.close();

  // ---- typing while the fox still saves (2.0.0-rc.20). Its answer brings the
  // settings as they were sent. What was changed on the page after the click is
  // not among them: it stays as it is, and it is unsaved. (It was replaced,
  // and nothing on the page told.)
  const slowSave = ms => (e, entry) => (entry.method === 'POST' && (e === '/api/config' || e === '/api/config/payload') ? ms : undefined);
  const saves = p => p.sent('/api/config').length;
  // how often the page itself writes into a field: each time puts the cursor at its end
  const writes = (e, name) => {
    const of = Object.getOwnPropertyDescriptor(El.prototype, name) || { get() { return this['_' + name]; }, set(v) { this['_' + name] = v; } };
    let n = 0;
    e['_' + name] = e[name];
    Object.defineProperty(e, name, { configurable: true, get: () => of.get.call(e), set: v => { n++; of.set.call(e, v); } });
    return () => n;
  };
  for (const [takes, when] of [[undefined, 5], [100, 50], [800, 300], [800, 805], [5000, 2000]]) {
    fresh();
    fox = new Fox();
    p = await open('typing ' + when + ' ms after Save, the request takes ' + (takes || 10) + ' ms', fox, { how: slowSave(takes) });
    p.type('cwMessage1', 'MOI');
    p.type('idCallsign', 'on0abc');
    await pass(1000);
    p.$('save').click();
    await pass(when);
    check(saves(p) === 1 && /cwMessage1: "MOE"/.test(fox.file) === (when < (takes || 10)), 'the save is under way');
    p.type('cwMessage2', 'VVV DE ON0FOX');
    p.type('cwMessage1', 'MOI MOI');
    p.$('txEnable').checked = false;
    p.$('form').fire('change');
    const wrote = [writes(p.$('cwMessage2'), 'value'), writes(p.$('cwMessage1'), 'value'), writes(p.$('txEnable'), 'checked')];
    await pass((takes || 10) + 15 - when);
    check(/cwMessage1: "MOI"/.test(fox.file) && /cwMessage2: ""/.test(fox.file) && /txEnable: true/.test(fox.file), 'saved as it was sent');
    check(p.$('cwMessage2').value === 'VVV DE ON0FOX' && p.$('cwMessage1').value === 'MOI MOI' && p.$('txEnable').checked === false,
      'what was changed since is still there: "' + p.$('cwMessage2').value + '", "' + p.$('cwMessage1').value + '", ' + p.$('txEnable').checked);
    check(wrote.every(n => n() === 0), 'and the page wrote nothing into those fields');
    check(p.$('idCallsign').value === 'ON0ABC', 'the others show what the fox saved: ' + p.$('idCallsign').value);
    check(!p.$('savebar').hidden, 'it is shown as unsaved');
    await pass(1000);
    check(!p.$('save').disabled && p.text('saveMsg') === 'Changes are not on the fox yet.', 'and can be saved: ' + p.text('saveMsg'));
    p.$('save').click();
    await pass((takes || 10) + 500);
    check(/cwMessage1: "MOI MOI"/.test(fox.file) && /cwMessage2: "VVV DE ON0FOX"/.test(fox.file) && /txEnable: false/.test(fox.file) && /idCallsign: "ON0ABC"/.test(fox.file), 'the next save brings it to the fox: ' + p.text('saveMsg'));
    check(p.$('savebar').hidden && saves(p) === 2, 'and then nothing is unsaved');
    p.close();
  }
  // changed and changed back before the answer: nothing is unsaved
  fresh();
  fox = new Fox();
  p = await open('typed and taken back while it saves', fox, { how: slowSave(800) });
  p.type('cwMessage1', 'MOI');
  await pass(1000);
  p.$('save').click();
  await pass(200);
  p.type('cwMessage1', 'MOIX');
  p.type('cwMessage2', 'V');
  await pass(200);
  p.type('cwMessage1', 'MOI');
  p.type('cwMessage2', '');
  await pass(1000);
  check(p.$('savebar').hidden && /cwMessage1: "MOI"/.test(fox.file) && p.$('cwMessage1').value === 'MOI' && p.$('cwMessage2').value === '', 'nothing is unsaved');
  p.close();
  // changed back to what was there before the save: that is not what the fox
  // has when the answer comes
  fresh();
  fox = new Fox();
  p = await open('the old text again while it saves', fox, { how: slowSave(800) });
  p.document.querySelector('[data-tab="setup"]').click();
  p.type('cwMessage1', 'MOI');
  await pass(1000);
  p.$('save').click();
  await pass(200);
  p.type('cwMessage1', 'MOE');
  p.$('fpSel').value = 'sample:hunt';
  p.$('fpSel').fire('change');
  check(p.$('fpApply').disabled, 'no payload can be chosen while it saves');
  p.$('fpApply').click();
  await pass(1500);
  check(/cwMessage1: "MOI"/.test(fox.file) && p.$('cwMessage1').value === 'MOE' && !p.$('savebar').hidden && p.sent('/api/config/payload').length === 0, 'the old text stays, as unsaved: ' + p.$('cwMessage1').value);
  p.type('cwMessage1', 'MOI');
  check(p.$('savebar').hidden && !p.$('fpApply').disabled, 'with what the fox has nothing is unsaved, and a payload can be chosen');
  p.close();
  // the payload, step by step: the row that is typed in stays where it is
  fresh();
  fox = new Fox();
  p = await open('a step is changed while it saves', fox, { how: slowSave(800) });
  p.document.querySelector('[data-tab="payload"]').click();
  await pass(500);
  const seconds = () => p.$('steps').querySelector('[data-p="Seconds"]'), wait = (e, v) => { e.value = v; e.fire('input'); };
  wait(seconds(), '40');
  await pass(1000);
  p.$('save').click();
  await pass(300);
  const box = seconds();
  wait(box, '4');
  await pass(1000);
  check(/wait 40/.test(fox.file) && /wait 4$/m.test(p.$('payload').value) && !p.$('savebar').hidden, 'the fox has the 40 s, the editor the 4 s: ' + JSON.stringify(p.$('payload').value));
  check(seconds() === box && p.$('steps').contains(box), 'the field typed in is still the one on the page');
  wait(box, '45');
  await pass(1000);
  p.$('save').click();
  await pass(1500);
  check(/wait 45/.test(fox.file) && p.$('savebar').hidden, 'and the next save has it: ' + p.text('saveMsg'));
  // the answer comes when the field was only clicked into, before the first key
  const next = seconds();
  wait(next, '46');
  await pass(1000);
  p.$('save').click();
  await pass(300);
  p.document.activeElement = next;
  await pass(1200);
  check(/wait 46/.test(fox.file) && p.$('savebar').hidden && seconds() === next, 'a field the keyboard is in is not taken away');
  p.document.activeElement = p.document.body;
  wait(next, '47');
  check(/wait 47$/m.test(p.$('payload').value) && !p.$('savebar').hidden, 'what is typed there still counts');
  p.document.activeElement = next;
  p.$('revert').click();
  await pass(500);
  check(/wait 46$/m.test(p.$('payload').value) && seconds() !== next && seconds().value === '46' && p.$('savebar').hidden, '"Discard changes" draws the steps the fox has');
  p.close();
  // one save at a time: a second one would name the revision before the first
  fresh();
  fox = new Fox();
  p = await open('Save again while it saves', fox, { how: slowSave(3000) });
  p.type('cwMessage1', 'MOI');
  await pass(1000);
  p.$('save').click();
  await pass(100);
  p.type('cwMessage2', 'V');
  await pass(1000); // (the fox has found nothing wrong with it by now)
  check(p.$('save').disabled && p.$('revert').disabled, 'neither Save nor Discard can be pressed');
  p.$('save').click();
  p.$('revert').click();
  await pass(3000);
  check(saves(p) === 1 && p.$('cwMessage2').value === 'V' && !p.$('save').disabled && !p.$('revert').disabled && !/Not saved/.test(p.text('saveMsg')), 'until the answer is there: ' + p.text('saveMsg'));
  p.$('save').click();
  await pass(4000);
  check(/cwMessage1: "MOI"/.test(fox.file) && /cwMessage2: "V"/.test(fox.file) && p.$('savebar').hidden, 'then the next one goes through');
  p.close();
  // refused for something that is put right by the time the answer comes
  fresh();
  fox = new Fox();
  fox.wrong = text => (/idCallsign: ""/.test(text) ? [{ level: 'error', key: 'idCallsign', text: 'no callsign' }] : []);
  p = await open('refused, and put right meanwhile', fox, { how: slowSave(800) });
  p.type('cwMessage1', 'MOI');
  await pass(1000);
  p.type('idCallsign', '');
  p.$('save').click(); // (before the page has asked the fox about it)
  await pass(200);
  p.type('idCallsign', 'ON0ABC');
  await pass(2000);
  check(/cwMessage1: "MOE"/.test(fox.file) && p.$('idCallsign').value === 'ON0ABC' && !p.$('savebar').hidden, 'nothing was saved, nothing typed is lost');
  check(!p.$('save').disabled && p.text('saveMsg') === 'Changes are not on the fox yet.' && !p.document.querySelector('.bad'), 'the page is about what stands there now: ' + p.text('saveMsg'));
  p.close();
  // something wrong is typed while it saves: the answer is about the text before it
  fresh();
  fox = new Fox();
  fox.wrong = text => (/idCallsign: ""/.test(text) ? [{ level: 'error', key: 'idCallsign', text: 'no callsign' }] : []);
  p = await open('something wrong is typed while it saves', fox, { how: slowSave(1500) });
  p.type('cwMessage1', 'MOI');
  await pass(1000);
  p.$('save').click();
  await pass(300);
  p.type('idCallsign', '');
  for (const ms of [1000, 1000]) { // before the answer, and after it
    await pass(ms);
    check(p.$('idCallsign').classList.contains('bad') && p.$('save').disabled && p.text('saveMsg') === '1 problem to fix before saving.', 'the page says so: ' + p.text('saveMsg'));
  }
  check(/cwMessage1: "MOI"/.test(fox.file) && /idCallsign: "ON0FOX"/.test(fox.file) && p.$('idCallsign').value === '' && !p.$('savebar').hidden, 'what was sent is saved, what was typed is still there');
  p.close();
  // no answer at all: not known, nothing lost, and the page does not wait for ever
  fresh();
  fox = new Fox();
  p = await open('typing, and the answer never comes', fox, { how: (e, entry) => (e === '/api/config' && entry.method === 'POST' ? 'unanswered' : undefined) });
  p.type('cwMessage1', 'MOI');
  await pass(1000);
  p.$('save').click();
  await pass(300);
  p.type('cwMessage2', 'V');
  await pass(30000);
  check(/does not know whether this was saved/.test(p.text('saveMsg')) && !p.$('save').disabled && !p.$('revert').disabled, 'after a while it says so: ' + p.text('saveMsg'));
  check(p.$('cwMessage1').value === 'MOI' && p.$('cwMessage2').value === 'V' && !p.$('savebar').hidden, 'and all of it is still there');
  p.close();
  // a payload chosen in Setup is a save too
  for (const what of ['a message', 'the payload']) {
    fresh();
    fox = new Fox();
    p = await open('typing in ' + what + ' while a payload chosen in Setup is saved', fox, { how: slowSave(800) });
    p.document.querySelector('[data-tab="setup"]').click();
    await pass(500);
    p.$('fpSel').value = 'sample:hunt';
    p.$('fpSel').fire('change');
    p.$('fpApply').click();
    await pass(300);
    if (what === 'a message') p.type('cwMessage2', 'VVV');
    else { p.$('payload').value = 'signal\nwait 31'; p.$('payload').fire('input'); }
    await pass(490);
    check(p.$('save').disabled && p.$('revert').disabled, 'no other save meanwhile');
    await pass(1000);
    check(/cwmsg2/.test(fox.file) && /cwMessage2: ""/.test(fox.file) && /Saved on the fox/.test(p.text('fpMsg')) && /cwmsg2/.test(p.text('fpText')), 'the chosen payload is on the fox: ' + p.text('fpMsg'));
    check(what === 'a message' ? p.$('cwMessage2').value === 'VVV' && /cwmsg2/.test(p.$('payload').value) : p.$('payload').value === 'signal\nwait 31', 'what was typed is still there');
    if (what === 'a message') check(seconds().value === '9', 'and the steps are those of the chosen payload: wait ' + seconds().value);
    check(!p.$('savebar').hidden && !p.$('save').disabled && !p.$('revert').disabled, 'as unsaved: ' + p.text('saveMsg'));
    p.$('save').click();
    await pass(2000);
    check((what === 'a message' ? /cwMessage2: "VVV"/.test(fox.file) && /cwmsg2/.test(fox.file) : /wait 31/.test(fox.file) && !/cwmsg2/.test(fox.file)) && p.$('savebar').hidden, 'and the save after it goes through: ' + p.text('saveMsg'));
    p.close();
  }

  // ---- "Load a config.txt" (2.0.0-rc.20). A browser reports no change when the file
  // that is still in the field is chosen again: after every failure the field must be
  // empty, or the page does nothing the second time.
  {
    const good = 'fmFreq: "145.500"\ncwWPM: 18\nidCallsign: "ON0TST"\npayload: |\n  id\n  wait 5\n';
    const file = (text, more) => Object.assign({ name: 'config.txt', size: Buffer.byteLength(text), text: () => Promise.resolve(text) }, more);
    const choose = async (file, ms) => {
      const field = p.$('import');
      if (field.value !== 'C:\\fakepath\\' + file.name) {
        field.files = [file];
        field._value = 'C:\\fakepath\\' + file.name;
        field.fire('change');
      }
      await pass(ms || 300);
    };
    const said = () => p.$('importMsg').className + ': ' + p.text('importMsg');
    const loaded = () => said() === 'hint: config.txt loaded. Check Setup and Payload, then save.' && p.$('cwWPM').value === '18' && p.$('idCallsign').value === 'ON0TST' && !p.$('savebar').hidden;
    const failures = [
      ['too large', f => choose(file(good + '#'.repeat(9000))), /^error: config\.txt is too large to be a config\.txt\.$/],
      ['the fox is not there', f => { p.how = () => 'refused'; return choose(file(good)); }, /^error: Not loaded: the fox did not answer\. Choose the file again\.$/],
      ['the request is lost', f => { p.how = path => path === '/api/config/validate' ? 'lost' : undefined; return choose(file(good), 60000); }, /^error: Not loaded: the fox did not answer\. Choose the file again\.$/],
      ['the answer is lost', f => { p.how = path => path === '/api/config/validate' ? 'unanswered' : undefined; return choose(file(good), 60000); }, /^error: Not loaded: the fox did not answer\. Choose the file again\.$/],
      ['the file cannot be read', f => choose(file(good, { text: () => Promise.reject(new Error('NotReadableError')) })), /^error: Not loaded: this browser could not read config\.txt\.$/],
      ['the fox refuses it', f => { f.token = 'session-2'; return choose(file(good)); }, /^error: this page is from before the fox restarted: reload it$/],
      ['loaded, with problems in it', f => { f.wrong = t => /cwWPM: 99/.test(t) ? [{ sev: 'error', key: 'cwWPM', line: 0, msg: '5 to 60' }] : []; return choose(file(good.replace('18', '99'))); }, /^error: config\.txt loaded, with problems: see Setup and Payload\.$/],
    ];
    for (const [what, fail, message] of failures) {
      fresh();
      fox = new Fox();
      p = await open('load a config.txt: ' + what, fox);
      const was = fox.file;
      await fail(fox);
      check(message.test(said()), 'said: ' + said());
      check(p.$('import').value === '', 'the field is empty again');
      check(what.startsWith('loaded') || (p.$('cwWPM').value === '24' && p.$('savebar').hidden), 'the form is as it was');
      // put right, and the same file chosen again
      p.how = () => undefined;
      fox.token = 'session-1';
      await choose(file(good));
      check(loaded() && p.$('import').value === '', 'the same file, chosen again, is loaded: ' + said());
      check(fox.file === was, 'nothing is saved by that');
      p.close();
    }
  }

  // ---- the sentence under "Slot" says what stands in the field (2.0.0-rc.20). It
  // followed typing only: after "Load a config.txt" it was still about the old slot,
  // and stayed so when that was saved.
  {
    const NONE = 'No slot: the payload repeats all the time.', minute = (s, c) => 'This fox transmits during minute ' + s + ' of every ' + c + ' minutes.';
    const says = (slot, sentence, when) => check(p.$('ardfSlot').value === String(slot) && p.text('slotHint') === sentence, when + ': slot ' + p.$('ardfSlot').value + ', "' + p.text('slotHint') + '"');
    fresh();
    fox = new Fox();
    p = await open('the sentence under "Slot"', fox);
    const load = async (slot, cycle) => {
      const text = fox.file.replace(/ardfSlot: .*/, 'ardfSlot: ' + slot).replace(/ardfCycleMin: .*/, 'ardfCycleMin: ' + cycle);
      p.$('import').files = [{ name: 'config.txt', size: text.length, text: () => Promise.resolve(text) }];
      p.$('import').fire('change');
      await pass(300);
    };
    says(2, minute(2, 5), 'page opened');
    await load(3, 5);
    says(3, minute(3, 5), 'a file with slot 3 is loaded');
    p.$('revert').click();
    await pass(300);
    says(2, minute(2, 5), '"Discard changes"');
    await load(3, 6);
    p.$('save').click();
    await pass(1000);
    says(3, minute(3, 6), 'slot 3 of 6 is loaded and saved');
    check(/ardfSlot: 3\nardfCycleMin: 6\n/.test(fox.file) && p.$('savebar').hidden, 'and the fox has it');
    await load(0, 5);
    says(0, NONE, 'a file with slot 0 is loaded');
    p.type('ardfSlot', '4');
    says(4, minute(4, 5), 'typed');
    // typed while a save is under way: that is what stays, in the field and in the sentence
    p.how = slowSave(800);
    await pass(1000);
    p.$('save').click();
    await pass(300);
    p.type('ardfSlot', '1');
    await pass(1500);
    check(/ardfSlot: 4\n/.test(fox.file), 'slot 4 is saved');
    says(1, minute(1, 5), 'typed while it saves');
    p.close();
  }

  // ---- the time that is left of "arm", in the fox's own seconds
  for (const left of [600, 120, 59, 1]) {
    fresh();
    fox = new Fox();
    fox.more = { rf: 'bench', rfText: 'armed from the serial port', benchLeft: left };
    p = await open('arm, ' + left + ' s left', fox);
    check(p.text('sRfWhy').includes('(' + left + ' s left)'), 'shown as ' + p.text('sRfWhy'));
    p.close();
  }
  // ---- how long a payload takes: never "1 min 60 s"
  fresh();
  fox = new Fox();
  p = await open('durations', fox);
  for (const [ms, text] of [[999, '999 ms'], [59900, '59.9 s'], [59950, '1 min 0 s'], [119400, '1 min 59 s'], [119600, '2 min 0 s'], [3599700, '60 min 0 s'], [3661000, '61 min 1 s']]) {
    fox.totalMs = ms;
    p.type('cwMessage1', 'MOE ' + ms); // (any change: the page asks the fox again)
    await pass(1000);
    check(p.text('planTotal') === text, ms + ' ms reads "' + p.text('planTotal') + '"');
  }
  p.close();
  // ---- what the fox is
  fresh();
  fox = new Fox();
  p = await open('the serial number', fox);
  check(p.text('sSerial') === 'SFX-00001' && p.text('sChip') === 'E660000000000000', 'the serial number and the chip are shown');
  fox.more = { serial: '' };
  await pass(3000);
  check(p.text('sSerial') === 'none', 'and that there is none');
  p.close();

  console.log('web page (' + path.relative(process.cwd(), path.join(WEB, 'app.js')) + '): ' + checks + ' checks, ' + failed + ' failed');
  process.exit(failed ? 1 : 0);
})().catch(e => { console.error('FAIL page_check.js [' + scene + '] ' + e.stack); process.exit(1); });
