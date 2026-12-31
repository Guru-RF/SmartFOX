// 2.0.0-rc.17 on the real page in Chromium, against the simulator (the real
// API and RF policy on real time).
//
// Part "worker": the page reports in for its own RF test from a worker
// (rc.16). A worker that runs but whose requests do not reach the fox (a
// browser that does not let a worker made from the page's own text talk to
// the page's origin, as some do under a content security policy) told the
// rc.16 page "I reported" once a second - with a failure - and the page's
// own timer, which stands behind the worker, never took over. Nothing
// reached the fox, and every test longer than 5 s ended as "the web page no
// longer reported in". Here the worker's requests are made to fail inside
// the browser (its fetch is replaced before its code runs); the page's own
// requests are untouched.
//
// Part "file": the Audio files page. Each file has Play / Stop (heard in
// this browser, nothing transmitted) and next to it Transmit / Stop
// transmitting (that one file, once, on the radio; nothing played here).
// What the fox is asked for is read off the page's own requests; what it
// then did, off the fox's status. The simulator runs the real API, the real
// policy and the real checks of a file's content, on real time, for as long
// as the file lasts; it has no transmitter and no audio output (the fox's
// own players are run in test/host/net_tests.cpp and audio_tests.cpp).
//
//   FOXSIM_SAVED=1 FOXSIM_DEMO=1 FOXSIM_LONG=1 FOXSIM_WPM=2 foxsim 2m <A>
//   FOXSIM_SAVED=1 foxsim 80m <B>      FOXSIM_DEMO=1 foxsim 2m <C> inhibit
//   FOXSIM_DATA=data FOXSIM_FREE=196952 foxsim 2m <D>
//   FOXSIM_DATA=data FOXSIM_FREE=196952 foxsim 2m <E> rfbench        (2.0.0-rc.19)
//   NODE_PATH=... node test/host/browser_firststep.js <A> <B> <C> <screenshot dir or ''> [<D> [<E>]]
// BASELINE=1: go on after a failed check and list them. ONLY=worker|file|rc18|rc19.
const { chromium } = require('playwright-core');
const assert = require('assert');

(async () => {
  const [pa, pb, pc, shots] = process.argv.slice(2); // (and a fifth: the port of the rc.18 simulator)
  const only = process.env.ONLY || '';
  const browser = await chromium.launch({ executablePath: process.env.CHROME || '/usr/bin/chromium', headless: true, args: ['--autoplay-policy=no-user-gesture-required'] });
  let n = 0, red = 0;
  const ok = (cond, what) => {
    n++;
    if (!cond && process.env.BASELINE) { red++; console.log('RED  ' + what); return; }
    assert.ok(cond, what);
    console.log('ok   ' + what);
  };
  const sleep = ms => new Promise(r => setTimeout(r, ms));
  const errs = [];
  const baseOf = p => `http://127.0.0.1:${p}`;

  // How the worker's requests fail: 'reject' at once, 'hang' never answered
  // (the worker's own 2.5 s limit ends each), 'http500' / 'http403' answered
  // with an error or a refusal (as a fox would refuse a request it takes for
  // one from another site).
  const BREAK_WORKER = how => {
    const B = window.Blob;
    const pre = {
      reject: 'self.fetch=function(){return Promise.reject(new TypeError("blocked"));};',
      hang: 'self.fetch=function(u,o){return new Promise(function(res,rej){if(o&&o.signal)o.signal.addEventListener("abort",function(){rej(new Error("aborted"));});});};',
      http500: 'self.fetch=function(){return Promise.resolve({status:500});};',
      http403: 'self.fetch=function(){return Promise.resolve({status:403});};',
    }[how];
    window.Blob = function (parts, opt) {
      if (opt && /javascript/.test(opt.type || '')) parts = [pre].concat(parts);
      return new B(parts, opt);
    };
    window.Blob.prototype = B.prototype;
  };

  const open = async (base, opt = {}) => {
    const ctx = await browser.newContext({ viewport: { width: 1100, height: 1100 } });
    if (opt.init) await ctx.addInitScript(opt.init, opt.arg);
    const page = await ctx.newPage();
    page.on('pageerror', e => errs.push('pageerror ' + e.message));
    const sent = [];
    page.on('request', r => { if (r.method() !== 'GET') sent.push({ t: Date.now(), p: new URL(r.url()).pathname, b: r.postData() || '', worker: !r.frame || (() => { try { r.frame(); return false; } catch (e) { return true; } })() }); });
    await page.goto(base + '/');
    await page.waitForFunction(() => document.getElementById('rf').textContent.startsWith('RF'));
    if (opt.ack !== false && !(await page.isHidden('#antModal'))) await page.click('#antOk');
    const fox = async () => (await ctx.request.get(base + '/api/state')).json();
    return { ctx, page, sent, fox, base,
      keeps: () => sent.filter(x => x.p === '/api/test/keep'),
      tests: () => sent.filter(x => x.p === '/api/test'),
      idle: async () => { for (let i = 0; i < 150; i++) { const s = await fox(); if (!s.rfOn && !s.test) return s; await sleep(100); } throw new Error('still on'); },
      onAir: async () => { for (let i = 0; i < 60; i++) { const s = await fox(); if (s.rfOn) return s; await sleep(100); } throw new Error('not on'); } };
  };
  const tab = (page, t) => page.click('[data-tab=' + t + ']');

  // ============================================================== worker
  if (!only || only === 'worker') {
    const A = baseOf(pa);
    for (const how of ['reject', 'hang', 'http500', 'http403']) {
      const o = await open(A, { init: BREAK_WORKER, arg: how });
      const { page } = o;
      await tab(page, 'test');
      await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length >= 5);
      await page.click('[data-rftest=cwmsg3]'); // at 2 wpm: far longer than the 5 s
      const s0 = await o.onAir();
      await sleep(8000);
      const s = await o.fox();
      ok(s.rfOn === true && s.test === 'cwmsg3' && s.rfRun === s0.rfRun,
        `worker requests ${how}: after 8 s the test still runs (` + (s.rfOn ? 'running' : s.rfEnd) + ')');
      ok(s.rfOn && s.rfLast && s.rfLast.keeps >= 4 && s.rfLast.keepGapMs < 4000,
        `... the fox counted the page's own reports (${s.rfLast && s.rfLast.keeps}, longest gap ${s.rfLast && s.rfLast.keepGapMs} ms)`);
      if (s.rfOn) await page.click('#rfStop');
      const e = await o.idle();
      ok(e.rfEnd === 'stopped', `... and STOP ends it (${e.rfEnd})`);
      await o.ctx.close();
    }
    // a worker that works: the page's own timer adds nothing to it
    {
      const o = await open(A);
      const { page } = o;
      await tab(page, 'test');
      await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length >= 5);
      await page.click('[data-rftest=cwmsg3]');
      await o.onAir();
      await sleep(6000);
      const s = await o.fox();
      const k = o.keeps().length;
      ok(s.rfOn === true && k >= 5 && k <= 8, `a working worker: the test runs and about one report a second is sent (${k} in 6 s), none doubled by the page`);
      // the page is closed: nothing reports, the test ends within the 5 s
      const req = await browser.newContext();
      await o.ctx.close();
      const t0 = Date.now();
      let end = null;
      while (Date.now() - t0 < 9000 && !end) { const st = await (await req.request.get(A + '/api/state')).json(); if (!st.rfOn && !st.test) end = st; else await sleep(100); }
      ok(end && end.rfEnd === 'stopped: the web page no longer reported in' && Date.now() - t0 < 6500, 'page closed: the test ends within the 5 s, as before (' + (Date.now() - t0) + ' ms)');
      ok(end && end.rfLast.keeps >= 5 && end.rfLast.keepAgeMs >= 4900 && end.rfLast.keepAgeMs < 6500 && end.rfLast.keepRefused === 0,
        `... and the fox says what it saw: ${end && end.rfLast.keeps} reports accepted, the last ${end && end.rfLast.keepAgeMs} ms before the end, none refused`);
      await req.close();
    }
  }


  if (!only || only === 'file') {
    const A = baseOf(pa);
    // Sound made in this browser is counted: every source that is started.
    const COUNT_AUDIO = () => {
      window.__starts = 0;
      const st = AudioBufferSourceNode.prototype.start;
      AudioBufferSourceNode.prototype.start = function (...a) { window.__starts++; return st.apply(this, a); };
    };
    const starts = t => t.page.evaluate(() => window.__starts);
    const rowBtn = (name, sel) => `#files tr:has(td:text-is("${name}")) ${sel}`;
    const text = (t, sel) => t.page.textContent(sel);
    const snap = async t => {
      const g = async p => (await t.ctx.request.get(A + p)).text();
      return JSON.stringify([await g('/api/config.txt'), await g('/api/presets'), await g('/api/files')]);
    };
    const shot = async (t, name) => { if (shots) await t.page.screenshot({ path: `${shots}/${name}.png`, fullPage: true }); };

    let t = await open(A, { init: COUNT_AUDIO });
    await tab(t.page, 'files');
    await t.page.waitForSelector(rowBtn('demo.wav', '[data-pv]'));
    const before = await snap(t);
    const names = await t.page.$$eval('#files tbody tr td:first-child', e => e.map(x => x.textContent));
    const nPlay = await t.page.locator('#files [data-pv]').count(), nTx = await t.page.locator('#files [data-filetx]').count();
    ok(names.length >= 8 && nPlay === names.length && nTx === names.length, `every one of the ${names.length} audio files has Play and, next to it, Transmit`);
    ok(await t.page.isVisible('#fileRf') && (await text(t, '#fileRfStatus')) === 'TX off' && await t.page.isDisabled('#fileRfStop') &&
      await t.page.isEnabled(rowBtn('demo.mod', '[data-filetx]')), 'the page has its own radio state ("TX off") and STOP; Transmit can be pressed');
    ok(/Transmit<\/b> sends that one file once/.test(await t.page.innerHTML('#p-files .hint')) && /145\.\d+/.test(await text(t, '#fileRfFreq')), 'it says what Transmit does, and on which frequency');
    await shot(t, 'files-idle');

    // ---- Play is not RF
    await t.page.click(rowBtn('demo.mod', '[data-pv]'));
    await t.page.waitForFunction(() => window.__starts === 1);
    let s = await t.fox();
    ok(t.tests().length === 0 && !s.rfOn && s.test === '' && (await text(t, '#fileRfStatus')) === 'TX off', 'Play: heard in this browser, no request for a test, the fox transmits nothing');
    ok((await text(t, rowBtn('demo.mod', '[data-pv]'))) === 'Stop' && (await text(t, rowBtn('demo.mod', '[data-filetx]'))) === 'Transmit', 'its Play is now Stop; its Transmit is unchanged');

    // ---- Transmit is not Play: exactly that file, once (and what played here stops)
    const seq0 = s.rfSeq;
    await t.page.click(rowBtn('demo.mod', '[data-filetx]'));
    s = await t.onAir();
    ok(t.tests().length === 1 && t.tests()[0].b === `kind=file&full=1&name=demo.mod&rf=1&ack=antenna-v1&seq=${seq0}`, 'Transmit: one request, for that file by its exact name: ' + t.tests()[0].b);
    ok(s.test === 'file' && s.testFile === 'demo.mod' && s.testRf && s.rfOn, 'the fox transmits that file (its status names it)');
    await t.page.waitForFunction(() => /^TRANSMITTING: audio file demo\.mod/.test(document.getElementById('fileRfStatus').textContent));
    ok((await starts(t)) === 1 && /Stopped in this browser/.test(await text(t, '#pvMsg')) && (await text(t, rowBtn('demo.mod', '[data-pv]'))) === 'Play',
      'nothing is played in this browser for it, and what was playing here was stopped, with the reason');
    ok((await text(t, rowBtn('demo.mod', '[data-filetx]'))) === 'Stop transmitting' && await t.page.isEnabled(rowBtn('demo.mod', '[data-filetx]')) &&
      await t.page.isDisabled(rowBtn('demo.wav', '[data-filetx]')) && await t.page.isDisabled(rowBtn('demo.wav', '[data-pv]')) && await t.page.isEnabled('#fileRfStop') &&
      await t.page.isDisabled(rowBtn('demo.wav', '.del')),
      'while it is on the air: its button is "Stop transmitting", STOP is live, no other Transmit, Play or Delete');
    await shot(t, 'files-transmitting');
    // the list cannot be read while the fox transmits: the rows stay
    await tab(t.page, 'test'); await tab(t.page, 'files');
    await sleep(400);
    ok((await t.page.locator('#files [data-filetx]').count()) === names.length && await t.page.isEnabled('#fileRfStop'), 'the rows and STOP stay while the fox serves no file list');
    ok(/^TRANSMITTING: audio file demo\.mod/.test(await text(t, '#rfStatus')), 'the Test page shows the same transmission');
    let end = await t.idle();
    ok(end.rfEnd === 'finished' && end.rfLast.kind === 'file' && end.rfLast.file === 'demo.mod' && end.rfLast.carrierMs >= 3500 && end.rfLast.carrierMs < 4800 && end.rfSeq === seq0 + 1,
      `it ends by itself at the file's end: "${end.rfEnd}", carrier on ${end.rfLast.carrierMs} ms, one test`);
    await t.page.waitForFunction(() => /audio file demo\.mod.*sent to its end, once/.test(document.getElementById('fileRfMsg').textContent));
    ok((await text(t, rowBtn('demo.mod', '[data-filetx]'))) === 'Transmit' && await t.page.isEnabled(rowBtn('demo.wav', '[data-filetx]')) && (await text(t, '#fileRfStatus')) === 'TX off' && (await starts(t)) === 1,
      'the page says so, the buttons are back, and nothing was played here');
    ok((await snap(t)) === before, 'configuration, saved payloads and files are what they were');
    ok(t.keeps().length >= 3 && t.keeps().every(k => /^run=\d+&key=[0-9a-f]{16}$/.test(k.b) && k.b.startsWith('run=' + seq0 + '&') && k.b === t.keeps()[0].b), 'the page reported in for that test only, with the key it was given');
    await shot(t, 'files-finished');

    // ---- each kind of file, to its end
    for (const [name, lo, hi] of [['demo.wav', 300, 1500], ['demo.rtttl', 1500, 3200], ['long.wav', 8800, 10000]]) {
      const n0 = t.tests().length;
      await t.page.click(rowBtn(name, '[data-filetx]'));
      s = await t.onAir();
      end = await t.idle();
      ok(t.tests().length === n0 + 1 && s.testFile === name && end.rfEnd === 'finished' && end.rfLast.file === name && end.rfLast.carrierMs >= lo && end.rfLast.carrierMs <= hi,
        `${name}: that file, to its end (${end.rfLast.carrierMs} ms, "${end.rfEnd}", ${end.rfLast.keeps} reports)`);
      await t.page.waitForFunction(() => document.getElementById('fileRfStatus').textContent === 'TX off' && !document.querySelector('[data-filetx]').disabled);
    }

    // ---- Stop: the row's own button, and STOP
    for (const how of ['row', 'stop']) {
      await t.page.click(rowBtn('long.wav', '[data-filetx]'));
      await t.onAir();
      await t.page.waitForFunction(() => /^TRANSMITTING/.test(document.getElementById('fileRfStatus').textContent));
      await sleep(1200);
      const t0 = Date.now();
      await t.page.click(how === 'row' ? rowBtn('long.wav', '[data-filetx]') : '#fileRfStop');
      end = await t.idle();
      ok(end.rfEnd === 'stopped' && Date.now() - t0 < 1500 && end.rfLast.carrierMs < 4000, `${how === 'row' ? '"Stop transmitting"' : 'STOP'} ends it at once ("${end.rfEnd}", carrier on ${end.rfLast.carrierMs} ms)`);
      await t.page.waitForFunction(() => /not sent to its end \(stopped\)/.test(document.getElementById('fileRfMsg').textContent) && !document.querySelector('[data-filetx]').disabled);
    }
    ok((await starts(t)) === 1, 'still nothing more played in this browser');

    // ---- refused: the reason, nothing transmitted, nothing else started, no preview instead
    const gone = 'slow.wav';
    for (const [name, re, prep] of [['junk.wav', /not a WAV file/], ['cut.mod', /cut short|not a/], ['junk.rtttl', /./], ['stereo.wav', /mono|stereo|channel/i],
      [gone, /not on the fox/, async () => { const st = await t.fox(); await t.ctx.request.delete(A + '/api/files/' + gone, { headers: { 'X-Fox-Token': st.token } }); }]]) {
      const s0 = await t.fox(), n0 = t.tests().length, a0 = await starts(t);
      if (prep) await prep();
      await t.page.click(rowBtn(name, '[data-filetx]'));
      await t.page.waitForFunction(() => /^Not started, nothing was transmitted/.test(document.getElementById('fileRfMsg').textContent));
      const msg = await text(t, '#fileRfMsg');
      await sleep(600);
      s = await t.fox();
      ok(re.test(msg) && t.tests().length === n0 + 1 && !s.rfOn && s.test === '' && s.rfEnd === s0.rfEnd && JSON.stringify(s.rfLast) === JSON.stringify(s0.rfLast) && (await starts(t)) === a0,
        `${name}: refused, nothing sent, nothing else started, nothing played instead: ${msg.slice(0, 110)}`);
      await tab(t.page, 'test'); await tab(t.page, 'files'); // (another press starts from a clean note)
      await t.page.waitForSelector(rowBtn('demo.wav', '[data-filetx]:not([disabled])'));
    }
    await shot(t, 'files-refused');
    // what a page cannot ask for: other names, paths, patterns, a time, a repeat
    {
      let st = await t.fox();
      for (const [body, code] of [['kind=file&full=1&name=DEMO.WAV', 404], ['kind=file&full=1&name=demo', 422], ['kind=file&full=1&name=demo.*', 422],
        ['kind=file&full=1&name=..%2Fconfig.txt', 422], ['kind=file&full=1&name=config.txt', 422], ['kind=file&full=1&name=notes.txt', 422],
        ['kind=file&name=demo.wav', 422], ['kind=file&full=1&sec=30&name=demo.wav', 422], ['kind=file&full=1', 422]]) {
        st = await t.fox(); // (a request the fox looked at uses its number up)
        const r = await t.ctx.request.post(A + '/api/test', { headers: { 'X-Fox-Token': st.token, 'Content-Type': 'text/plain' }, data: body + '&rf=1&ack=antenna-v1&seq=' + st.rfSeq });
        const s1 = await t.fox();
        ok(r.status() === code && !s1.rfOn && s1.test === '', `refused, nothing started: ${body} -> ${r.status()} ${((await r.json()).error || '').slice(0, 60)}`);
      }
      st = await t.fox();
      const r = await t.ctx.request.post(A + '/api/test', { headers: { 'Content-Type': 'text/plain' }, data: 'kind=file&full=1&name=demo.wav&rf=1&ack=antenna-v1&seq=' + st.rfSeq });
      ok(r.status() === 403 && !(await t.fox()).rfOn, 'without the session token: 403');
    }

    // ---- two tabs
    {
      const u = await open(A, { init: COUNT_AUDIO });
      await tab(u.page, 'files');
      await u.page.waitForSelector(rowBtn('demo.wav', '[data-filetx]:not([disabled])'));
      await sleep(2300); // (the first tab's next status: the requests above used numbers up)
      await t.page.click(rowBtn('long.wav', '[data-filetx]'));
      await t.onAir();
      await u.page.waitForFunction(() => /^TRANSMITTING: audio file long\.wav/.test(document.getElementById('fileRfStatus').textContent));
      ok(await u.page.isDisabled(rowBtn('demo.wav', '[data-filetx]')) && (await text(u, rowBtn('long.wav', '[data-filetx]'))) === 'Stop transmitting' && await u.page.isEnabled('#fileRfStop'),
        'another tab sees the transmission, cannot start another, and has STOP');
      const st = await u.fox();
      const r = await u.ctx.request.post(A + '/api/test', { headers: { 'X-Fox-Token': st.token, 'Content-Type': 'text/plain' }, data: 'kind=file&full=1&name=demo.mod&rf=1&ack=antenna-v1&seq=' + st.rfSeq });
      const d = await u.ctx.request.delete(A + '/api/files/long.wav', { headers: { 'X-Fox-Token': st.token } });
      const p = await u.ctx.request.put(A + '/api/files/long.wav', { headers: { 'X-Fox-Token': st.token, 'Content-Type': 'application/octet-stream' }, data: 'xx' });
      s = await u.fox();
      ok(r.status() === 409 && d.status() === 409 && p.status() === 409 && s.testFile === 'long.wav' && s.rfOn, 'a second start, deleting the file and replacing it are refused while it is on the air (409); it goes on');
      await sleep(5500); // past the 5 s: the first tab keeps it, the second never reported for it
      s = await u.fox();
      ok(s.rfOn && s.testFile === 'long.wav' && u.keeps().length === 0, 'only the tab that started it reports in for it; it is still on after 5 s');
      await u.page.click('#fileRfStop');
      end = await t.idle();
      ok(end.rfEnd === 'stopped', 'STOP from the other tab ends it');
      await u.ctx.close();
    }

    // ---- the page goes away
    {
      await sleep(2300);
      await t.page.waitForSelector(rowBtn('long.wav', '[data-filetx]:not([disabled])'));
      await t.page.click(rowBtn('long.wav', '[data-filetx]'));
      await t.onAir();
      await sleep(1500);
      const req = await browser.newContext();
      const foxNow = async () => (await req.request.get(A + '/api/state')).json();
      const t0 = Date.now();
      await t.ctx.close();
      let e2 = null;
      for (let i = 0; i < 80; i++) { const x = await foxNow(); if (!x.rfOn && !x.test) { e2 = x; break; } await sleep(100); }
      ok(e2 && e2.rfEnd === 'stopped: the web page no longer reported in' && Date.now() - t0 < 5600 && e2.rfLast.file === 'long.wav' && e2.rfLast.carrierMs < 7500,
        `page closed in the middle of a file: off ${Date.now() - t0} ms later ("${e2 && e2.rfEnd}")`);
      await req.close();
    }
    // ---- the fox starts it, the page never hears so
    {
      t = await open(A, { init: COUNT_AUDIO });
      await t.page.route('**/api/test', async route => {
        try { await route.fetch(); } catch (e) {}
        await route.abort('connectionreset');
      });
      await tab(t.page, 'files');
      await t.page.waitForSelector(rowBtn('long.wav', '[data-filetx]:not([disabled])'));
      await t.page.click(rowBtn('long.wav', '[data-filetx]'));
      s = await t.onAir();
      const t0 = Date.now();
      await t.page.waitForFunction(() => /did not answer this request/.test(document.getElementById('fileRfMsg').textContent));
      ok(await t.page.isEnabled('#fileRfStop') && /^TRANSMITTING: audio file long\.wav/.test(await text(t, '#fileRfStatus')), 'no answer to the start: the page says it does not know, shows what the fox does, and STOP is live');
      end = await t.idle();
      ok(end.rfEnd === 'stopped: the web page no longer reported in' && t.keeps().length === 0 && Date.now() - t0 < 6000 && t.tests().length === 1 && (await starts(t)) === 0,
        `the page did not take it for its own: off within 5 s (${Date.now() - t0} ms), not sent again, nothing played instead`);
      await t.ctx.close();
    }

    // ---- 80 m: no audio files; hard inhibit: Play only
    {
      const u = await open(baseOf(pb));
      const st = await u.fox();
      const r = await u.ctx.request.post(baseOf(pb) + '/api/test', { headers: { 'X-Fox-Token': st.token, 'Content-Type': 'text/plain' }, data: 'kind=file&full=1&name=demo.wav&rf=1&ack=antenna-v1&seq=' + st.rfSeq });
      ok(r.status() === 422 && /80 m fox transmits no audio files/.test((await r.json()).error) && !(await u.fox()).rfOn && await u.page.isHidden('#tabFiles'), '80 m: no Audio files page, and a request for a file is refused (422)');
      await u.ctx.close();
      const v = await open(baseOf(pc), { init: COUNT_AUDIO, ack: false });
      await tab(v.page, 'files');
      await v.page.waitForSelector(rowBtn('demo.wav', '[data-pv]'));
      ok((await v.page.locator('#files [data-filetx]').count()) === 0 && await v.page.isHidden('#fileRf') && await v.page.isHidden('#fileRfHint'), 'locked-off bench firmware: no Transmit, no radio box');
      await v.page.click(rowBtn('demo.wav', '[data-pv]'));
      await v.page.waitForFunction(() => window.__starts === 1);
      const sv = await v.fox();
      const r2 = await v.ctx.request.post(baseOf(pc) + '/api/test', { headers: { 'X-Fox-Token': sv.token, 'Content-Type': 'text/plain' }, data: 'kind=file&full=1&name=demo.wav&rf=1&ack=antenna-v1&seq=' + sv.rfSeq });
      ok(r2.status() >= 400 && r2.status() < 500 && !(await v.fox()).rfOn && (await v.fox()).rf === 'inhibit', `... Play works there, and a request to transmit a file is refused (${r2.status()})`);
      await shot(v, 'files-inhibit');
      await v.ctx.close();
    }
  }


  // ---- 2.0.0-rc.18: the repository's own tunes and MODs (a fourth simulator:
  // FOXSIM_DATA=data FOXSIM_FREE=196952 foxsim 2m <D>). A tune is heard as
  // the fox's own sine samples; a file with two tunes as two tunes; a MOD of
  // 130 KB is accepted for the radio, one of 185 KB is refused with the
  // numbers. The simulator does the fox's sum of memory, not its pieces
  // (those are in test/host/mod_mem_tests.cpp).
  const pd = process.argv[6];
  if (pd && (!only || only === 'rc18')) {
    const D = baseOf(pd);
    const REC = () => {
      window.__bufs = [];
      const st = AudioBufferSourceNode.prototype.start;
      AudioBufferSourceNode.prototype.start = function (...a) {
        const d = this.buffer.getChannelData(0);
        let peak = 0, step = 0, last = 0, zero = 0;
        for (let i = 0; i < d.length; i++) { const v = Math.abs(d[i]); if (v > peak) peak = v; const s = Math.abs(d[i] - last); if (s > step) step = s; last = d[i]; if (d[i] === 0) zero++; }
        window.__bufs.push({ len: d.length, rate: this.buffer.sampleRate, peak, step, zero });
        return st.apply(this, a);
      };
    };
    const rowBtn = (name, sel) => `#files tr:has(td:text-is("${name}")) ${sel}`;
    const t = await open(D, { init: REC });
    await tab(t.page, 'files');
    await t.page.waitForSelector(rowBtn('elysium.mod', '[data-pv]'));
    // Play: the tunes
    for (const [name, ms] of [['mario.rtttl', 6150], ['doom-map.rtttl', 24426]]) {
      const k = await t.page.evaluate(() => window.__bufs.length);
      await t.page.click(rowBtn(name, '[data-pv]'));
      await t.page.waitForFunction(k0 => window.__bufs.length > k0, k);
      const b = await t.page.evaluate(k0 => window.__bufs[k0], k);
      ok(b.rate === 32000 && b.len === ms * 32, `${name} in Chromium: ${b.len} samples at ${b.rate} Hz, ${ms} ms` + (name === 'doom-map.rtttl' ? ' (its two tunes, each at its own tempo; rc.17 made 29808 ms of it)' : ''));
      ok(b.peak > 0.89 && b.peak <= 0.9001 && b.step < 0.4, `${name}: a sine of at most 0.9 of full scale, no step between two samples over ${b.step.toFixed(2)} (rc.17: a rectangle, steps of 0.5)`);
      await t.page.click(rowBtn(name, '[data-pv]'));
      ok(t.tests().length === 0 && !(await t.fox()).rfOn, `${name}: played here only, nothing transmitted`);
    }
    // Play: the MOD, whole
    {
      const k = await t.page.evaluate(() => window.__bufs.length);
      await t.page.click(rowBtn('elysium.mod', '[data-pv]'));
      await t.page.waitForFunction(k0 => window.__bufs.length > k0, k, { timeout: 60000 });
      const b = await t.page.evaluate(k0 => window.__bufs[k0], k);
      ok(b.rate === 22050 && b.len === 4910976, `elysium.mod in Chromium: ${b.len} samples at ${b.rate} Hz (222.7 s), as the fox's player makes them`);
      await t.page.click(rowBtn('elysium.mod', '[data-pv]'));
    }
    // Transmit: the 130 KB MOD is accepted, by its name, and timed
    {
      const s0 = await t.fox();
      await t.page.click(rowBtn('elysium.mod', '[data-filetx]'));
      const s = await t.onAir();
      ok(t.tests().length === 1 && t.tests()[0].b === `kind=file&full=1&name=elysium.mod&rf=1&ack=antenna-v1&seq=${s0.rfSeq}` && s.test === 'file' && s.testFile === 'elysium.mod' && s.rfPass === 223,
        `Transmit elysium.mod (130,010 bytes) with ${196952} bytes free: accepted, that file, ${s.rfPass} s in all`);
      await t.page.waitForFunction(() => /^TRANSMITTING: audio file elysium\.mod, about 223 s/.test(document.getElementById('fileRfStatus').textContent));
      await sleep(6500); // past the 5 s
      const s2 = await t.fox();
      ok(s2.rfOn && s2.testFile === 'elysium.mod', 'it is still on after 6.5 s (reported in for)');
      if (shots) await t.page.screenshot({ path: `${shots}/files-elysium-transmitting.png`, fullPage: true });
      await t.page.click('#fileRfStop');
      const end = await t.idle();
      ok(end.rfEnd === 'stopped' && end.rfLast.file === 'elysium.mod', 'STOP ends it');
    }
    // Transmit: the 185 KB MOD does not fit next to the web page: refused with the numbers
    {
      await t.page.waitForSelector(rowBtn('musiklinjen.mod', '[data-filetx]:not([disabled])'));
      const n0 = t.tests().length, s0 = await t.fox();
      await t.page.click(rowBtn('musiklinjen.mod', '[data-filetx]'));
      await t.page.waitForFunction(() => /^Not started, nothing was transmitted/.test(document.getElementById('fileRfMsg').textContent));
      const msg = await t.page.textContent('#fileRfMsg');
      await sleep(500);
      const s = await t.fox();
      // (2.0.0-rc.19: and where it does play in this firmware)
      ok(/not enough memory free to load this MOD: it needs 184930 bytes and 24000 beside it, 196952 are free; this firmware plays a MOD from the drive only in a test without RF/.test(msg) && t.tests().length === n0 + 1 && !s.rfOn && s.test === '' && JSON.stringify(s.rfLast) === JSON.stringify(s0.rfLast),
        'musiklinjen.mod (184,930 bytes), regular firmware: refused with what it needs, what is free and where it does play; nothing transmitted, nothing else started: ' + msg.slice(0, 260));
      if (shots) await t.page.screenshot({ path: `${shots}/files-mod-too-large.png`, fullPage: true });
    }
    // (2.0.0-rc.19) Play: that same file is heard in this browser as ever: decoded here, whole,
    // by the page's own player; the fox is asked for the file's bytes and for nothing else
    {
      const n0 = t.tests().length, k = await t.page.evaluate(() => window.__bufs.length);
      await t.page.click(rowBtn('musiklinjen.mod', '[data-pv]'));
      await t.page.waitForFunction(k0 => window.__bufs.length > k0, k, { timeout: 90000 });
      const b = await t.page.evaluate(k0 => window.__bufs[k0], k);
      const s = await t.fox();
      ok(b.rate === 22050 && b.len === 7361172, `musiklinjen.mod in Chromium (Play): ${b.len} samples at ${b.rate} Hz (333.8 s), the count of the fox's own player; decoded in the browser`);
      ok(t.tests().length === n0 && !s.rfOn && s.test === '', 'Play asked the fox for no test and nothing was transmitted');
      await t.page.click(rowBtn('musiklinjen.mod', '[data-pv]'));
    }
    await t.ctx.close();
  }

  // ---- 2.0.0-rc.19: the manual-RF bench firmware (a fifth simulator:
  // FOXSIM_DATA=data FOXSIM_FREE=196952 foxsim 2m <E> rfbench), the one
  // firmware that plays a MOD from the drive with the transmitter on. The
  // same file, the same free memory: accepted by its exact name and timed.
  // The simulator has no drive, no cache and no player: what is shown here
  // is the page and the API (the players are in mod_stream_tests.cpp,
  // mod_sink_tests.cpp and modfile_fat_tests.cpp).
  const pe = process.argv[7];
  if (pe && (!only || only === 'rc19')) {
    const E = baseOf(pe);
    const rowBtn = (name, sel) => `#files tr:has(td:text-is("${name}")) ${sel}`;
    const t = await open(E, {});
    await tab(t.page, 'files');
    await t.page.waitForSelector(rowBtn('musiklinjen.mod', '[data-filetx]:not([disabled])'));
    const s0 = await t.fox();
    ok(/rfmanual|rfbench/.test(JSON.stringify(s0)) || s0.rfManual === true, 'the fifth simulator is the manual-RF bench firmware');
    await t.page.click(rowBtn('musiklinjen.mod', '[data-filetx]'));
    const s = await t.onAir();
    const mine = t.tests().filter(x => /name=musiklinjen\.mod/.test(x.b));
    ok(mine.length === 1 && /^kind=file&full=1&name=musiklinjen\.mod&rf=1&ack=/.test(mine[0].b) && s.test === 'file' && s.testFile === 'musiklinjen.mod',
      'Transmit musiklinjen.mod (184,930 bytes) with 196,952 bytes free, manual-RF bench firmware: accepted, that file by its exact name');
    ok(s.rfPass >= 334 && s.rfPass <= 336, `its whole length is told before it starts: ${s.rfPass} s (the song is 334.1 s)`);
    await t.page.waitForFunction(() => /^TRANSMITTING: audio file musiklinjen\.mod, about 33\d s/.test(document.getElementById('fileRfStatus').textContent));
    await sleep(6500); // past the 5 s
    const s2 = await t.fox();
    ok(s2.rfOn && s2.testFile === 'musiklinjen.mod', 'it is still on after 6.5 s (the page reports in)');
    if (shots) await t.page.screenshot({ path: `${shots}/files-musiklinjen-from-the-drive-rfmanual.png`, fullPage: true });
    await t.page.click('#fileRfStop');
    const end = await t.idle();
    ok(end.rfEnd === 'stopped' && end.rfLast.file === 'musiklinjen.mod' && !end.rfOn, 'STOP ends it');
    await t.ctx.close();
  }

  if (!process.env.BASELINE) assert.deepStrictEqual(errs, [], 'page errors: ' + errs.join('; '));
  await browser.close();
  console.log(process.env.BASELINE ? `\n${n} checks, ${red} RED` : `\nfirst step and file transmit: ${n} browser checks passed`);
  if (process.env.BASELINE && red) process.exit(0);
})().catch(e => { console.error('FAIL ' + (e && e.message)); process.exit(1); });
