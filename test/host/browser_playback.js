// 2.0.0-rc.16 on the real page in Chromium, against the simulator (the real
// API and RF policy on real time):
//   - RF tests have no time from the page and are sent to their own end
//   - the page's reports during its own test come from a worker: they go on
//     while the page's main thread is busy and while its timers are slowed
//     down (as a browser does to a page in the background), and they end
//     with the page
//   - a status that does not come does not use up the connections that the
//     reports need (through a proxy that withholds status answers)
//   - "Play" on the Audio files page: decoded and played in the browser,
//     never a request that could start a transmission
//
//   FOXSIM_SAVED=1 FOXSIM_DEMO=1 FOXSIM_WPM=4 foxsim 2m <A> rfbench
//   FOXSIM_SAVED=1 FOXSIM_SLOW_PCT=140 foxsim 2m <B> rfbench
//   FOXSIM_SAVED=1 foxsim 80m <C> rfbench
//   NODE_PATH=... node test/host/browser_playback.js <A> <B> <C> [screenshot dir]
// BASELINE=1: go on after a failed check and list them (what an older page
// and firmware fail). ONLY=lease|preview|ui: one part.
//
// What this is not: a hidden or frozen tab cannot be produced in headless
// Chromium. The slowed timers are a model of it (the page's timer functions
// are wrapped); the busy main thread and the withheld answers are real.
const { chromium } = require('playwright-core');
const assert = require('assert');
const http = require('http');
const path = require('path');
const FoxAudio = require(path.join(__dirname, '..', '..', 'web', 'preview.js'));

(async () => {
  const [pa, pb, pc, shots] = process.argv.slice(2);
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

  // The page's timers, slowed down on demand: with window.__slow set, no
  // timer of the page fires within 20 s of the one before.
  const SLOW = () => {
    const si = window.setInterval.bind(window), st = window.setTimeout.bind(window);
    let last = 0;
    const may = () => { if (!window.__slow) return true; const t = Date.now(); if (t - last < 20000) return false; last = t; return true; };
    window.setInterval = (fn, ms, ...a) => si(() => { if (may()) fn(...a); }, ms);
    window.setTimeout = (fn, ms, ...a) => { const again = () => { if (may()) fn(...a); else st(again, 250); }; return st(again, ms); };
  };
  // What the page plays: every buffer handed to the audio output.
  const AUDIO = () => {
    window.__au = { starts: [], stops: 0, ctx: [] };
    const AC = window.AudioContext;
    window.AudioContext = function (...a) { const c = new AC(...a); window.__au.ctx.push(c); return c; };
    window.AudioContext.prototype = AC.prototype;
    const start = AudioBufferSourceNode.prototype.start, stop = AudioBufferSourceNode.prototype.stop;
    AudioBufferSourceNode.prototype.start = function (...a) {
      const d = this.buffer.getChannelData(0), ctx = this.context;
      let h = 2166136261, sq = 0, peak = 0;
      for (let i = 0; i < d.length; i++) {
        const v = Math.round(d[i] * 32768) & 0xFFFF;
        h ^= v & 0xFF; h = Math.imul(h, 16777619) >>> 0; h ^= v >> 8; h = Math.imul(h, 16777619) >>> 0;
        sq += d[i] * d[i];
        if (Math.abs(d[i]) > peak) peak = Math.abs(d[i]);
      }
      const rec = { len: d.length, rate: this.buffer.sampleRate, hash: h, rms: Math.sqrt(sq / d.length), peak, at: performance.now(), t0: ctx.currentTime, ended: false, state: ctx.state };
      window.__au.starts.push(rec);
      this.addEventListener('ended', () => { rec.ended = true; rec.took = performance.now() - rec.at; rec.played = ctx.currentTime - rec.t0; });
      return start.apply(this, a);
    };
    AudioBufferSourceNode.prototype.stop = function (...a) { window.__au.stops++; return stop.apply(this, a); };
  };
  const hashOf = f32 => {
    let h = 2166136261;
    for (let i = 0; i < f32.length; i++) {
      const v = Math.round(f32[i] * 32768) & 0xFFFF;
      h ^= v & 0xFF; h = Math.imul(h, 16777619) >>> 0; h ^= v >> 8; h = Math.imul(h, 16777619) >>> 0;
    }
    return h;
  };

  const open = async (base, opt = {}) => {
    const ctx = await browser.newContext({ viewport: { width: 1100, height: 1000 } });
    const page = await ctx.newPage();
    if (opt.slow) await page.addInitScript(SLOW);
    if (opt.audio) await page.addInitScript(AUDIO);
    page.on('pageerror', e => errs.push('pageerror ' + e.message));
    page.on('console', m => { if (m.type() === 'error' && !/Failed to load resource/.test(m.text())) errs.push('console ' + m.text()); });
    const sent = [], all = [];
    ctx.on('request', r => {
      all.push(r.method() + ' ' + r.url());
      if (r.method() !== 'GET') sent.push(new URL(r.url()).pathname + ' ' + (r.postData() || ''));
    });
    await page.goto(base + '/');
    await page.waitForFunction(() => !document.getElementById('antModal').hidden);
    await page.click('#antOk');
    await page.click('[data-tab=test]');
    if (!opt.busy) await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length >= 4, null, { timeout: 15000 });
    return { ctx, page, sent, all, keeps: () => sent.filter(p => p.startsWith('/api/test/keep')).length };
  };
  const fox = async (ctx, base) => (await ctx.request.get(base + '/api/state')).json();
  const idle = async (ctx, base) => {
    for (let i = 0; i < 100; i++) {
      if (!(await fox(ctx, base)).rfOn) return;
      await sleep(100);
    }
    throw new Error('still on');
  };
  // Starts an RF test with the page's own button (an older page: with its time field).
  const start = async (page, kind) => {
    if (await page.$('#rfSec')) await page.fill('#rfSec', '30');
    const accepted = page.waitForResponse(r => r.url().endsWith('/api/test') && r.status() === 200);
    await page.click('[data-rftest=' + kind + ']');
    await accepted;
  };
  const stopIt = async (ctx, base, page) => {
    if (page && !page.isClosed() && await page.isEnabled('#rfStop')) await page.click('#rfStop');
    else {
      const s = await fox(ctx, base);
      await ctx.request.post(base + '/api/test/stop', { headers: { 'X-Fox-Token': s.token, Origin: base }, data: '' });
    }
    await idle(ctx, base);
  };

  const A = baseOf(pa), B = baseOf(pb), C = baseOf(pc);

  // =================================================================== ui
  if (!only || only === 'ui') {
    const { ctx, page, sent } = await open(A);
    // ---- nothing on the page sets a time for a transmission
    const ui = await page.evaluate(() => ({
      gone: ['rfSec', 'payRfSec', 'payRfGo', 'rfPayGo', 'rfFreqGo'].filter(id => document.getElementById(id)),
      numbers: document.querySelectorAll('#rfBox input[type=number], #payRf input[type=number]').length,
      kinds: Array.from(document.querySelectorAll('[data-rftest]')).map(b => b.dataset.rftest).join(','),
      text: document.getElementById('p-test').textContent + document.getElementById('payRf').textContent,
      setup: document.getElementById('p-setup').textContent,
      offset: !!document.getElementById('txOffsetHz'), nominal: !!document.getElementById('fmFreq'),
    }));
    ok(ui.gone.length === 0 && ui.numbers === 0, 'no time field and no timed-test button on the Test page or under the payload editor (' + ui.gone.join(',') + ')');
    ok(ui.kinds === 'id,cwmsg1,cwmsg2,cwmsg3,payload', 'the transmit buttons: callsign, three messages, one full pass of a payload (' + ui.kinds + ')');
    ok(!/30 s|1 to 60|Timed test|Test frequency|cut off after|at most \(seconds/.test(ui.text) && !/Test frequency/.test(ui.setup), 'no words about timed tests or the frequency test are left');
    ok(ui.offset && ui.nominal, 'the frequency and the TX frequency offset are still set on the Setup page');
    // ---- the callsign: one request, without a time, sent to its end
    const before = await fox(ctx, A);
    await start(page, 'id');
    const req = sent.filter(p => p.startsWith('/api/test '))[0] || '';
    ok(/^\/api\/test kind=id&full=1&rf=1&ack=antenna-v1&seq=\d+$/.test(req), 'the request for the callsign names no time: ' + req);
    await page.waitForFunction(() => /TRANSMITTING: callsign, about \d+ s in all/.test(document.getElementById('rfStatus').textContent), null, { timeout: 5000 });
    ok(true, 'while it is on the air the page says what is sent and for about how long, not a countdown to a cutoff');
    for (let i = 0; i < 600 && (await fox(ctx, A)).rfOn; i++) await sleep(100);
    const after = await fox(ctx, A);
    ok(after.rfEnd === 'finished' && after.rfLast.kind === 'id' && after.rfLast.carrierMs >= before.rfPass * 0, 'it ended by itself when the callsign was through: "' + after.rfEnd + '" after ' + (after.rfLast.carrierMs / 1000).toFixed(1) + ' s');
    await page.waitForFunction(() => /sent to its end, once/.test(document.getElementById('rfDid').textContent), null, { timeout: 5000 });
    ok(!(await page.evaluate(() => document.getElementById('rfDid').className)).includes('error'), 'and the page reports it as sent to its end');
    ok(!('rfMax' in after) && !('rfFullMax' in after) && !('testS' in (after.tx || {})), 'the status has no time limits for the page to offer');
    // ---- what older pages sent is refused by name, and starts nothing
    const tok = after.token, hdr = { 'X-Fox-Token': tok, Origin: A, 'Content-Type': 'text/plain' };
    for (const [body, re] of [['kind=id&sec=10', /were removed in firmware 2\.0\.0-rc\.16/], ['kind=payload&src=active&sec=30', /were removed/], ['kind=payload&src=active&full=1&sec=30', /were removed/],
      ['kind=freqtest', /frequency test was removed/], ['kind=freqtest&sec=30', /frequency test was removed/], ['kind=id', /./], ['kind=payloadfull&src=active&full=1', /./]]) {
      const s0 = await fox(ctx, A);
      const r = await ctx.request.post(A + '/api/test', { headers: hdr, data: body + '&rf=1&ack=antenna-v1&seq=' + s0.rfSeq });
      const j = await r.json().catch(() => ({}));
      const s1 = await fox(ctx, A);
      ok(r.status() === 422 && re.test(j.error || '') && !s1.rfOn && !s1.testRf && s1.test === '', 'refused, nothing started: ' + body + ' -> ' + r.status() + ' ' + (j.error || '').slice(0, 70));
    }
    // a test without RF still takes its seconds
    {
      const r = await ctx.request.post(A + '/api/test', { headers: hdr, data: 'kind=led&sec=5' });
      const s1 = await fox(ctx, A);
      ok(r.status() === 200 && s1.test === 'led' && !s1.rfOn && !s1.testRf, 'a test without RF is started with its seconds as before, and transmits nothing');
      await ctx.request.post(A + '/api/test/stop', { headers: hdr, data: '' });
    }
    if (shots) { await page.screenshot({ path: path.join(shots, 'rc16-test-page.png'), fullPage: true }); }
    await ctx.close();

    // ---- a fox that takes 40 % longer than it worked out: still to the end
    {
      const { ctx, page } = await open(B);
      await page.selectOption('#rfPay', 'saved:p01');
      await page.waitForFunction(() => !document.getElementById('rfPayFull').disabled);
      const accepted = page.waitForResponse(r => r.url().endsWith('/api/test') && r.status() === 200);
      const t0 = Date.now();
      await page.click('#rfPayFull');
      await accepted;
      const s0 = await fox(ctx, B);
      for (let i = 0; i < 900 && (await fox(ctx, B)).rfOn; i++) await sleep(100);
      const s1 = await fox(ctx, B), took = (Date.now() - t0) / 1000;
      ok(s1.rfEnd === 'finished' && took > s0.rfPass * 1.25, 'a pass worked out as ' + s0.rfPass + ' s that took ' + took.toFixed(1) + ' s was not cut: "' + s1.rfEnd + '"');
      await page.waitForFunction(() => /sent to its end, once/.test(document.getElementById('rfDid').textContent), null, { timeout: 5000 });
      ok(true, 'the page reports it as sent to its end');
      await ctx.close();
    }
    // ---- 80 m: the same page without the audio files
    {
      const { ctx, page, sent } = await open(C);
      const kinds = await page.evaluate(() => Array.from(document.querySelectorAll('[data-rftest]')).map(b => b.dataset.rftest).join(','));
      ok(kinds === 'id,cwmsg1,cwmsg2,cwmsg3,payload' && !(await page.$('#rfSec')), '80 m: the same transmit buttons, no time field');
      await start(page, 'cwmsg1');
      ok(/kind=cwmsg1&full=1&rf=1/.test(sent.filter(p => p.startsWith('/api/test '))[0] || ''), '80 m: message 1 is asked for without a time');
      for (let i = 0; i < 600 && (await fox(ctx, C)).rfOn; i++) await sleep(100);
      ok((await fox(ctx, C)).rfEnd === 'finished', '80 m: and ends by itself as "finished"');
      ok((await page.evaluate(() => document.querySelectorAll('[data-pv]').length)) === 0 && !(await page.isVisible('[data-tab=files]')), '80 m: no Audio files page and no Play button, as before');
      await ctx.close();
    }
  }

  // ================================================================ lease
  if (!only || only === 'lease') {
    // ---- 1. the page's main thread is busy for 8 s (real): the test goes on
    {
      const { ctx, page } = await open(A);
      await start(page, 'cwmsg2');
      await sleep(1500);
      ok((await fox(ctx, A)).rfOn === true, 'message 2 runs');
      await page.evaluate(() => { const t = Date.now(); while (Date.now() - t < 8000) { /* a page that is busy */ } });
      const s = await fox(ctx, A);
      ok(s.rfOn === true && s.rfEnd === 'running', 'after 8 s in which the page itself could do nothing, the test still runs (' + s.rfEnd + ')');
      await stopIt(ctx, A, page);
      ok((await fox(ctx, A)).rfEnd === 'stopped', 'and STOP ends it');
      await ctx.close();
    }
    // ---- 2. the page's timers slowed down as in a background tab (a model)
    {
      const { ctx, page, keeps } = await open(A, { slow: true });
      await start(page, 'cwmsg2');
      await sleep(1200);
      const k0 = keeps();
      await page.evaluate(() => { window.__slow = true; });
      await sleep(12000);
      const s = await fox(ctx, A);
      ok(s.rfOn === true && s.rfEnd === 'running', 'with the page\'s timers held back for 12 s the test still runs (' + s.rfEnd + ')');
      ok(keeps() - k0 >= 9, 'reports kept arriving once a second (' + (keeps() - k0) + ' in 12 s)');
      await page.evaluate(() => { window.__slow = false; });
      await stopIt(ctx, A, page);
      await ctx.close();
    }
    // ---- 3. the status does not come (real: a proxy withholds it)
    {
      const st = { stall: false, held: [] };
      const proxy = http.createServer((req, res) => {
        const chunks = [];
        req.on('data', c => chunks.push(c));
        req.on('end', () => {
          if (st.stall && req.method === 'GET' && req.url === '/api/state') { st.held.push(res); return; } // never answered
          const h = Object.assign({}, req.headers, { host: '127.0.0.1:' + pa });
          if (h.origin) h.origin = A;
          const up = http.request({ host: '127.0.0.1', port: pa, method: req.method, path: req.url, headers: h }, r => { res.writeHead(r.statusCode, r.headers); r.pipe(res); });
          up.on('error', () => res.destroy());
          up.end(Buffer.concat(chunks));
        });
      });
      await new Promise(r => proxy.listen(0, '127.0.0.1', r));
      const P = baseOf(proxy.address().port);
      const { ctx, page, keeps } = await open(P);
      await start(page, 'cwmsg2');
      await sleep(1200);
      st.stall = true;
      const k0 = keeps();
      await sleep(12000);
      const s = await fox(ctx, A);
      ok(s.rfOn === true && s.rfEnd === 'running', 'with every status answer withheld for 12 s the test still runs (' + s.rfEnd + ')');
      ok(keeps() - k0 >= 9, 'the reports were not kept waiting behind status requests (' + (keeps() - k0) + ' in 12 s, ' + st.held.length + ' status requests withheld)');
      // STOP still gets through
      await page.click('#rfStop');
      await idle(ctx, A);
      ok((await fox(ctx, A)).rfEnd === 'stopped', 'and STOP still reaches the fox');
      st.stall = false;
      st.held.forEach(r => r.destroy());
      await ctx.close();
      proxy.close();
    }
    // ---- 4. the worker ends with the page: closed, reloaded
    for (const how of ['closed', 'reloaded']) {
      const { ctx, page } = await open(A);
      await start(page, 'cwmsg2');
      await sleep(1500);
      const t0 = Date.now();
      if (how === 'closed') await page.close(); else await page.reload();
      let s;
      for (let i = 0; i < 80; i++) { s = await fox(ctx, A); if (!s.rfOn) break; await sleep(100); }
      const took = Date.now() - t0;
      ok(!s.rfOn && /no longer reported in/.test(s.rfEnd) && took < 6500, 'the page is ' + how + ': nothing reports in any more, the fox ends the test after ' + (took / 1000).toFixed(1) + ' s ("' + s.rfEnd + '")');
      await ctx.close();
    }
    // ---- 5. a second tab does not keep the first one's test alive
    {
      const one = await open(A);
      await start(one.page, 'cwmsg2');
      const page2 = await one.ctx.newPage();
      const sent2 = [];
      page2.on('request', r => { if (r.method() !== 'GET') sent2.push(new URL(r.url()).pathname); });
      await page2.goto(A + '/');
      await sleep(2500);
      ok(sent2.filter(p => p === '/api/test/keep').length === 0, 'a second tab of the same browser sends no reports for a test it did not start');
      await one.page.close();
      const t0 = Date.now();
      let s;
      for (let i = 0; i < 80; i++) { s = await fox(one.ctx, A); if (!s.rfOn) break; await sleep(100); }
      ok(!s.rfOn && /no longer reported in/.test(s.rfEnd) && Date.now() - t0 < 6500, 'the starting tab closed: the test ends although the second tab is open ("' + s.rfEnd + '")');
      await one.ctx.close();
    }
    // ---- 6. no worker in this browser: the page's own timer reports
    {
      const ctx = await browser.newContext({ viewport: { width: 1100, height: 1000 } });
      const page = await ctx.newPage();
      await page.addInitScript(() => { window.Worker = function () { throw new Error('no workers here'); }; });
      page.on('pageerror', e => errs.push('pageerror ' + e.message));
      await page.goto(A + '/');
      await page.waitForFunction(() => !document.getElementById('antModal').hidden);
      await page.click('#antOk');
      await page.click('[data-tab=test]');
      await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length >= 4, null, { timeout: 15000 });
      await start(page, 'cwmsg2');
      await sleep(7000);
      const s = await fox(ctx, A);
      ok(s.rfOn === true && s.rfEnd === 'running', 'without workers the page reports with its own timer: after 7 s the test still runs');
      await stopIt(ctx, A, page);
      await ctx.close();
    }
    // ---- the page is allowed its worker, and nothing else new
    {
      const r = await (await browser.newContext()).request.get(A + '/');
      const csp = r.headers()['content-security-policy'] || '';
      ok(/worker-src blob:/.test(csp) && /default-src 'none'/.test(csp) && /connect-src 'self'/.test(csp) && !/https?:/.test(csp), 'content security policy: a worker from the page itself, still no outside source (' + csp + ')');
    }
  }

  // ============================================================== preview
  if (!only || only === 'preview') {
    const { ctx, page, sent, all } = await open(A, { audio: true });
    const listBefore = await (await ctx.request.get(A + '/api/files')).text();
    const stBefore = await fox(ctx, A);
    await page.click('[data-tab=files]');
    await page.waitForFunction(() => document.querySelectorAll('[data-pv]').length >= 3, null, { timeout: 10000 }).catch(() => {});
    const names = await page.evaluate(() => Array.from(document.querySelectorAll('[data-pv]')).map(b => b.dataset.pv + '=' + b.textContent).join(' '));
    ok(/demo\.wav=Play/.test(names) && /demo\.rtttl=Play/.test(names) && /demo\.mod=Play/.test(names), 'every audio file has a Play button (' + names + ')');
    const btn = name => '[data-pv="' + name + '"]';
    const au = () => page.evaluate(() => JSON.parse(JSON.stringify(window.__au ? { starts: window.__au.starts, stops: window.__au.stops, open: window.__au.ctx.filter(c => c.state !== 'closed').length, made: window.__au.ctx.length } : { starts: [], stops: 0, open: 0, made: 0 })));
    const msg = () => page.textContent('#pvMsg').catch(() => '');
    const bytes = async name => new Uint8Array(await (await ctx.request.get(A + '/api/files/' + name)).body());

    // ---- each format: the fox's file, decoded, played to its end
    for (const [name, rate, secs] of [['demo.wav', 8000, 0.5], ['demo.rtttl', 32000, 2.1], ['demo.mod', 22050, 3.8]]) {
      if (!(await page.$(btn(name)))) { ok(false, name + ': no Play button'); continue; }
      const want = await FoxAudio.decode(name, await bytes(name), { gain: 32 });
      const k = (await au()).starts.length;
      await page.click(btn(name));
      await page.waitForFunction(k0 => window.__au.starts.length > k0, k, { timeout: 15000 });
      let a = await au(), rec = a.starts[k];
      ok(rec.len === want.samples.length && rec.rate === rate && rec.hash === hashOf(want.samples), name + ': the samples handed to the audio output are the file\'s, as the fox\'s player makes them (' + rec.len + ' at ' + rec.rate + ' Hz)');
      ok(rec.rms > 0.02 && rec.peak > 0.1, name + ': and they are sound, not silence (rms ' + rec.rms.toFixed(3) + ', peak ' + rec.peak.toFixed(2) + ')');
      ok((await page.textContent(btn(name))) === 'Stop' && /Playing .* in this browser .*Not on the air/.test(await msg()), name + ': while it plays the button says Stop and the page says where it plays');
      await page.waitForFunction(k0 => window.__au.starts[k0].ended, k, { timeout: 15000 });
      a = await au();
      rec = a.starts[k];
      ok(rec.ended && rec.played >= secs * 0.9 && rec.took >= secs * 900 && a.stops === 0, name + ': it played to its own end: ' + rec.played.toFixed(2) + ' s of audio in ' + (rec.took / 1000).toFixed(2) + ' s, not stopped');
      await page.waitForFunction(nm => document.querySelector('[data-pv="' + nm + '"]').textContent === 'Play', name);
      ok(new RegExp('Played ' + name.replace('.', '\\.') + ' to its end .* Nothing was transmitted').test(await msg()) && a.open <= 1, name + ': then the button is Play again and the page says it was played to its end');
      await page.waitForFunction(() => window.__au.ctx.every(c => c.state === 'closed'), null, { timeout: 5000 });
    }
    if (shots) await page.screenshot({ path: path.join(shots, 'rc16-audio-files.png'), fullPage: true });
    // ---- a file below 8000 Hz: every sample twice, at twice the rate
    {
      const k = (await au()).starts.length;
      await page.click(btn('slow.wav'));
      await page.waitForFunction(k0 => window.__au.starts.length > k0, k, { timeout: 15000 });
      const rec = (await au()).starts[k];
      ok(rec.len === 8000 && rec.rate === 8000 && rec.rms > 0.02, 'a 4000 Hz WAV is played at its own speed (' + rec.len + ' samples at ' + rec.rate + ' Hz for 4000 at 4000 Hz)');
      await page.click(btn('slow.wav'));
    }
    // ---- one at a time; Stop
    {
      let a0 = await au();
      await page.click(btn('demo.mod'));
      await page.waitForFunction(k0 => window.__au.starts.length > k0, a0.starts.length, { timeout: 15000 });
      await sleep(400);
      await page.click(btn('demo.rtttl'));
      await page.waitForFunction(k0 => window.__au.starts.length > k0 + 1, a0.starts.length, { timeout: 15000 });
      let a = await au();
      ok(a.stops === a0.stops + 1 && a.open === 1 && !a.starts[a0.starts.length].ended, 'Play on another file stops the one playing: one audio output open, the first source stopped');
      ok((await page.textContent(btn('demo.mod'))) === 'Play' && (await page.textContent(btn('demo.rtttl'))) === 'Stop', 'and only the new file\'s button says Stop');
      await sleep(300);
      await page.click(btn('demo.rtttl'));
      await page.waitForFunction(() => window.__au.ctx.every(c => c.state === 'closed'), null, { timeout: 5000 });
      a = await au();
      ok(a.stops === a0.stops + 2 && (await page.textContent(btn('demo.rtttl'))) === 'Play' && /Stopped/.test(await msg()), 'Stop ends it at once: the output is closed, the button is Play again');
      await sleep(2500);
      ok(/Stopped/.test(await msg()) && (await au()).starts.length === a.starts.length, 'and nothing plays or is reported as played afterwards');
    }
    // ---- another file chosen while the first is still being read
    {
      const a0 = await au();
      let release;
      const gate = new Promise(r => { release = r; });
      await page.route('**/api/files/demo.mod', async route => { await gate; route.continue(); });
      await page.click(btn('demo.mod'));
      await sleep(200);
      ok((await page.textContent(btn('demo.mod'))) === 'Stop' && /Reading demo\.mod/.test(await msg()), 'while a file is being read its button already says Stop');
      await page.click(btn('demo.wav'));
      await page.waitForFunction(k0 => window.__au.starts.length > k0, a0.starts.length, { timeout: 15000 });
      release();
      await page.waitForFunction(k0 => window.__au.starts[k0].ended, a0.starts.length, { timeout: 15000 });
      await sleep(800);
      const a = await au();
      ok(a.starts.length === a0.starts.length + 1 && a.starts[a0.starts.length].len === 4000 && a.open === 0, 'the file chosen second is the one that plays; the first, arriving late, is dropped (one start, nothing left open)');
      await page.unroute('**/api/files/demo.mod');
      // ... and Stop while it is being read
      let release2;
      const gate2 = new Promise(r => { release2 = r; });
      await page.route('**/api/files/demo.wav', async route => { await gate2; route.continue().catch(() => {}); });
      await page.click(btn('demo.wav'));
      await sleep(200);
      await page.click(btn('demo.wav'));
      release2();
      await sleep(800);
      const b = await au();
      ok(b.starts.length === a.starts.length && b.open === 0 && (await page.textContent(btn('demo.wav'))) === 'Play', 'Stop while a file is being read gives it up: nothing plays when it arrives');
      await page.unroute('**/api/files/demo.wav');
    }
    // ---- leaving the Audio files page ends what plays
    {
      const a0 = await au();
      await page.click(btn('demo.mod'));
      await page.waitForFunction(k0 => window.__au.starts.length > k0, a0.starts.length, { timeout: 15000 });
      await page.click('[data-tab=setup]');
      await page.waitForFunction(() => window.__au.ctx.every(c => c.state === 'closed'), null, { timeout: 5000 });
      const a = await au();
      ok(a.stops === a0.stops + 1 && !a.starts[a0.starts.length].ended, 'going to another page of the site stops the preview and closes the audio output');
      await page.click('[data-tab=files]');
      await page.waitForFunction(() => document.querySelectorAll('[data-pv]').length >= 3);
      ok((await page.evaluate(() => Array.from(document.querySelectorAll('[data-pv]')).every(b => b.textContent === 'Play'))), 'back on it every button says Play');
    }
    // ---- files that are not what their names say: said, nothing played
    for (const [name, re] of [['junk.wav', /not a WAV file the fox can read/], ['stereo.wav', /16-bit mono WAV only/], ['cut.mod', /cut short/], ['junk.mod', /not a MOD file/], ['junk.rtttl', /not an RTTTL tune/]]) {
      const a0 = await au();
      await page.click(btn(name));
      await page.waitForFunction(() => /Cannot play/.test(document.getElementById('pvMsg').textContent), null, { timeout: 10000 });
      const m = await msg(), a = await au();
      ok(re.test(m) && /Nothing was transmitted/.test(m) && a.starts.length === a0.starts.length && a.open === 0 && (await page.textContent(btn(name))) === 'Play',
        name + ': ' + m);
    }
    // ---- the fox does not answer, or refuses
    {
      const a0 = await au();
      await page.route('**/api/files/demo.wav', route => route.abort());
      await page.click(btn('demo.wav'));
      await page.waitForFunction(() => /Cannot play/.test(document.getElementById('pvMsg').textContent), null, { timeout: 10000 });
      ok(/the fox did not answer/.test(await msg()) && (await au()).starts.length === a0.starts.length && (await page.textContent(btn('demo.wav'))) === 'Play', 'no answer from the fox: said, button back to Play');
      await page.unroute('**/api/files/demo.wav');
      await page.route('**/api/files/demo.wav', route => route.fulfill({ status: 404, contentType: 'application/json', body: '{"ok":false,"error":"no such file"}' }));
      await page.click(btn('demo.wav'));
      await page.waitForFunction(() => /no such file/.test(document.getElementById('pvMsg').textContent), null, { timeout: 10000 });
      ok((await au()).open === 0, 'a refusal by the fox is shown with the fox\'s words');
      await page.unroute('**/api/files/demo.wav');
    }
    // ---- none of this asked the fox for anything but the files
    {
      const tx = all.filter(u => /\/api\/test/.test(u) && !/\/api\/test\/choices/.test(u));
      const writes = sent.filter(p => !p.startsWith('/api/time'));
      ok(tx.length === 0 && writes.length === 0, 'the preview made no request that starts, keeps or stops a test, and changed nothing on the fox (' + tx.concat(writes).join(' | ') + ')');
      ok(all.every(u => u.split(' ')[1].startsWith(A + '/') || u.split(' ')[1].startsWith('blob:')), 'every request went to the fox itself: nothing from outside');
      const s = await fox(ctx, A);
      ok(s.rfSeq === stBefore.rfSeq && !s.rfOn && s.test === '' && s.rfEnd === stBefore.rfEnd && JSON.stringify(s.rfLast) === JSON.stringify(stBefore.rfLast), 'the fox started no test and transmitted nothing meanwhile');
      ok((await (await ctx.request.get(A + '/api/files')).text()) === listBefore, 'the fox\'s drive holds what it held before');
    }
    // ---- during an RF test the fox serves no files: Play says so, the test goes on
    {
      await page.click('[data-tab=test]');
      await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length >= 4, null, { timeout: 15000 });
      await start(page, 'cwmsg2');
      await sleep(800);
      await page.click('[data-tab=files]');
      const a0 = await au();
      await sleep(1500); // (the list is asked for again when the page is shown)
      if (await page.$(btn('demo.wav') + '[disabled]')) {
        // (2.0.0-rc.17: the rows stay, and Play is off while the fox runs a test)
        ok((await au()).starts.length === a0.starts.length && /^TRANSMITTING/.test(await page.textContent('#fileRfStatus')) && await page.isEnabled('#fileRfStop'),
          'during an RF test the fox does not hand out files: Play is off, the page shows the transmission and STOP, and nothing is played');
      } else if (await page.$(btn('demo.wav'))) {
        await page.click(btn('demo.wav'));
        await page.waitForFunction(() => /Cannot play/.test(document.getElementById('pvMsg').textContent), null, { timeout: 10000 });
        ok((await au()).starts.length === a0.starts.length, 'during an RF test the fox does not hand out files: Play says why and plays nothing (' + (await msg()).slice(0, 90) + ')');
      } else ok((await au()).starts.length === a0.starts.length && /RF test/.test(await page.textContent('#fsText')), 'during an RF test the fox does not hand out its file list: there is no Play button, and the page says why (' + (await page.textContent('#fsText')).slice(0, 80) + ')');
      await sleep(4500);
      const s = await fox(ctx, A);
      ok(s.rfOn === true && s.rfEnd === 'running', 'and the running test is not disturbed: still reported in for, still on');
      await stopIt(ctx, A);
    }
    await ctx.close();
  }

  await browser.close();
  if (!process.env.BASELINE) assert.deepStrictEqual(errs, [], 'page errors: ' + errs.join('; '));
  console.log(process.env.BASELINE ? `\n${n} checks, ${red} RED` + (errs.length ? '; page errors: ' + errs.join('; ') : '') : `\nproduction playback: ${n} browser checks passed`);
})().catch(e => { console.error('FAIL', e.message); process.exit(1); });
