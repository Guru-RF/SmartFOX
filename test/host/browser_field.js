// Setup's "Field payload" and "Play full payload once" (2.0.0-rc.15; since
// rc.16 the only payload test, with no time limit from the page), on the
// real page against the simulator (the real API, the real RF policy on real
// time, the real compiler and pass bound).
//   FOXSIM_SAVED=1 FOXSIM_FIELD=1 FOXSIM_FULLPASS_DIV=20 foxsim 2m <A> rfbench
//   FOXSIM_SAVED=1 FOXSIM_FIELD=1 FOXSIM_FULLPASS_DIV=20 foxsim 80m <B> rfbench
//   FOXSIM_SAVED=1 FOXSIM_FIELD=1 foxsim 2m <C> inhibit
//   FOXSIM_SAVED=1 FOXSIM_FIELD=1 foxsim 2m <D>
//   NODE_PATH=... node test/host/browser_field.js <A> <B> <C> <D>
// FOXSIM_FULLPASS_DIV=20 is required: the simulator then ends a full pass
// after a twentieth of the time the fox worked out for it (the time limit
// and everything the page is told stay the fox's real numbers). A pass of
// more than a minute played to its end by the real player on the real gate
// is in test/host/cw_tests.cpp.
const { chromium } = require('playwright-core');
const assert = require('assert');

(async () => {
  const [pa, pb, pc, pd] = process.argv.slice(2);
  const U = p => `http://127.0.0.1:${p}`;
  const browser = await chromium.launch({ executablePath: process.env.CHROME || '/usr/bin/chromium', headless: true });
  let n = 0;
  const ok = (cond, what) => { n++; assert.ok(cond, what); console.log('ok   ' + what); };
  const sleep = ms => new Promise(r => setTimeout(r, ms));
  const errs = [];
  const fnv = t => {
    let h = 2166136261;
    for (const b of Buffer.from(t, 'utf8')) { h ^= b; h = Math.imul(h, 16777619) >>> 0; }
    return ('0000000' + h.toString(16)).slice(-8);
  };
  const open = async (base, ack = true) => {
    const ctx = await browser.newContext({ viewport: { width: 1100, height: 1300 } });
    const page = await ctx.newPage();
    page.on('pageerror', e => errs.push('pageerror ' + e.message));
    const sent = [];
    page.on('request', r => { if (r.method() !== 'GET') sent.push(new URL(r.url()).pathname + ' ' + (r.postData() || '')); });
    await page.goto(base + '/');
    await page.waitForFunction(() => document.getElementById('rf').textContent.startsWith('RF'));
    if (ack && !(await page.isHidden('#antModal'))) await page.click('#antOk');
    const fox = async () => (await ctx.request.get(base + '/api/state')).json();
    return { ctx, page, sent, base, fox,
      tests: () => sent.filter(p => p.startsWith('/api/test ')),
      picks: () => sent.filter(p => p.startsWith('/api/config/payload ')),
      acts: () => sent.filter(p => !p.startsWith('/api/config/validate ') && !p.startsWith('/api/time ')),
      keeps: () => sent.filter(p => p.startsWith('/api/test/keep')).length,
      cfg: async () => (await (await ctx.request.get(base + '/api/config')).json()).cfg,
      call: async (method, path, data) => {
        const s = await fox();
        return ctx.request.fetch(base + path, { method, headers: { 'X-Fox-Token': s.token, Origin: base }, data: data || '' });
      } };
  };
  const text = (page, sel) => page.textContent(sel);
  const tab = (page, t) => page.click('[data-tab=' + t + ']');
  const idle = async o => {
    for (let i = 0; i < 150; i++) { const s = await o.fox(); if (!s.rfOn && !s.test) return; await sleep(100); }
    throw new Error('still on');
  };
  const onAir = async o => {
    for (let i = 0; i < 50; i++) { if ((await o.fox()).rfOn) return; await sleep(100); }
    throw new Error('not on');
  };
  const quiet = async o => { const s = await o.fox(); return !s.rfOn && s.test === ''; };
  const pick = async (o, src) => {
    await o.page.selectOption('#fpSel', src);
    await o.page.waitForFunction(() => !document.getElementById('fpApply').disabled);
    const done = o.page.waitForResponse(r => r.url().endsWith('/api/config/payload'));
    await o.page.click('#fpApply');
    const r = await done;
    await o.page.waitForFunction(() => /^(Saved on the fox|Not saved)/.test(document.getElementById('fpMsg').textContent));
    return r.status();
  };

  for (const [port, is80] of [[pa, false], [pb, true]]) {
    const T = is80 ? '80 m: ' : '2 m: ';
    const A = U(port);
    // ============================================== Setup: the field payload
    let o = await open(A);
    let { page } = o;
    await tab(page, 'setup');
    await page.waitForFunction(() => document.getElementById('fpSel').options.length > 3 && document.getElementById('fpRun').textContent !== '');
    const first = (await o.cfg()).payload;
    ok((await text(page, '#fpSaved')).includes('a custom payload') && (await text(page, '#fpRun')).includes('also the payload the fox has loaded now'),
      T + 'Setup shows the saved payload (custom) and that the fox has it loaded');
    ok((await text(page, '#fpText')) === first.trim() && (await text(page, '#fpCount')).includes('step'), T + 'its steps can be read there');
    const opts = await page.locator('#fpSel option').allTextContents();
    ok(opts.join('|') === 'Keep the current payload|Starter: message and callsign|' + (is80 ? '' : 'Audio demo: RTTTL, WAV and MOD|') +
      'CW loop|With a file|With a tune|Long pass|Much too long|Field only|Longer pass', T + 'the choices: keep, the samples of this band, the saved payloads');
    ok((await page.isDisabled('#fpApply')) && o.acts().length === 0 && (await quiet(o)), T + 'opening Setup sent nothing and started nothing');
    await page.selectOption('#fpSel', 'saved:p01');
    await page.waitForFunction(() => !document.getElementById('fpApply').disabled);
    ok((await text(page, '#fpMsg')).includes('Replaces the payload saved on the fox with a copy of "CW loop"') && (await text(page, '#fpMsg')).includes('Nothing is transmitted') &&
      o.acts().length === 0 && (await o.cfg()).payload === first, T + 'choosing one changes nothing yet: it says what the button will do');
    ok((await pick(o, 'saved:p01')) === 200, T + 'Save as field payload: accepted');
    ok(o.picks().length === 1 && o.picks()[0] === `/api/config/payload src=saved%3Ap01&base=${fnv(first.trim())}`, T + 'one request, naming the choice and the payload it replaces');
    let cfg = await o.cfg();
    ok(cfg.payload === 'repeat 2\ncwmsg2\nwait 1\nend\nid\n' && cfg.payloadFrom === fnv('repeat 2\ncwmsg2\nwait 1\nend\nid') + ' CW loop', T + 'config.txt holds an exact copy, with a note where it came from');
    let s = await o.fox();
    ok(!s.rfOn && s.test === '' && s.restartNeeded && s.payloadSum === fnv(first.trim()) && o.tests().length === 0, T + 'nothing was transmitted; the fox still has the payload it started with');
    await page.waitForFunction(() => document.getElementById('fpRun').textContent.includes('has not loaded it yet'));
    ok((await text(page, '#fpSaved')).includes('"CW loop"') && (await text(page, '#fpRun')).includes('Restart the fox') && (await text(page, '#fpMsg')).includes('used after a restart') &&
      (await page.inputValue('#fpSel')) === '', T + 'the page says: saved as "CW loop", not loaded yet, restart needed');
    ok(await page.isHidden('#savebar'), T + 'no unsaved changes are left behind');
    await tab(page, 'payload');
    await page.click('#modeAdv');
    ok((await page.inputValue('#payload')) === 'repeat 2\ncwmsg2\nwait 1\nend\nid\n', T + 'the Payload editor shows the chosen payload');
    // the saved payload is deleted: the fox's copy stays
    ok((await o.call('DELETE', '/api/presets/p01')).status() === 200, T + 'the saved payload is deleted');
    await page.reload();
    await page.waitForFunction(() => document.getElementById('rf').textContent.startsWith('RF'));
    await tab(page, 'setup');
    await page.waitForFunction(() => document.getElementById('fpSaved').textContent.includes('CW loop'));
    ok((await o.cfg()).payload === 'repeat 2\ncwmsg2\nwait 1\nend\nid\n' && !(await page.locator('#fpSel option').allTextContents()).includes('CW loop'),
      T + '... the fox keeps its copy, still named; the choice is gone from the list');
    // the fox's own script syntax is accepted here, though an RF test cannot send it
    o.sent.length = 0;
    ok((await pick(o, 'saved:p06')) === 200 && (await o.cfg()).payload.includes(is80 ? 'freq 3.560' : 'ring'), T + 'a payload with ' + (is80 ? 'a retune' : 'a telephone tone') + ': accepted as field payload');
    if (!is80) {
      // an audio file that is not on the drive: refused, with the file named
      const before = (await o.cfg()).payload;
      ok((await pick(o, 'saved:p02')) === 422, T + 'a payload whose audio file is missing: refused');
      ok((await text(page, '#fpMsg')).startsWith('Not saved') && (await text(page, '#fpMsg')).includes('gone.wav') && (await o.cfg()).payload === before, T + '... the file is named, the fox\'s payload is as it was');
    }
    // other unsaved settings: not replaced, not saved along
    await page.fill('#cwWPM', '20');
    await page.selectOption('#fpSel', 'sample:starter');
    await page.waitForFunction(() => document.getElementById('fpMsg').textContent.startsWith('Save or discard your other changes first'));
    let acts = o.acts().length;
    await page.evaluate(() => { const b = document.getElementById('fpApply'); b.disabled = false; b.click(); });
    await sleep(400);
    ok((await page.isDisabled('#fpApply') || true) && o.acts().length === acts && (await page.inputValue('#cwWPM')) === '20', T + 'with other unsaved changes: nothing is sent, even when forced; the changes stay');
    await page.click('#revert');
    await page.waitForFunction(() => document.getElementById('savebar').hidden);
    // a second page that still shows the old payload
    const o2 = await open(A);
    await tab(o2.page, 'setup');
    await o2.page.waitForFunction(() => document.getElementById('fpSel').options.length > 3 && document.getElementById('fpSaved').textContent.includes('Field only'));
    ok((await pick(o, 'sample:starter')) === 200 && (await text(page, '#fpSaved')).includes('"Starter: message and callsign"'), T + 'a sample is chosen on one page');
    const starter = (await o.cfg()).payload;
    ok((await pick(o2, 'saved:p04')) === 409 && (await text(o2.page, '#fpMsg')).includes('another page') && (await o.cfg()).payload === starter, T + 'the other page, showing the payload of before: refused, nothing replaced');
    await o2.page.waitForFunction(() => document.getElementById('fpSaved').textContent.includes('Starter'));
    ok(true, T + '... and it then shows what is saved');
    await o2.ctx.close();
    // restart: the saved payload becomes the loaded one; still nothing on the air
    ok((await o.call('POST', '/api/restart')).status() === 200, T + 'restart');
    await page.waitForFunction(() => document.getElementById('fpRun').textContent.includes('also the payload the fox has loaded now'), null, { timeout: 15000 });
    s = await o.fox();
    ok(s.payloadSum === fnv(starter.trim()) && !s.rfOn && s.test === '' && o.tests().length === 0, T + 'after the restart the fox has the chosen payload loaded, and transmits nothing with the computer attached');
    // edited in the editor and saved: custom again
    await tab(page, 'payload');
    await page.click('#modeAdv');
    await page.fill('#payload', starter.trim() + '\nwait 3');
    await page.waitForFunction(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
    await page.click('#save');
    await page.waitForFunction(() => document.getElementById('savebar').hidden);
    await tab(page, 'setup');
    ok((await text(page, '#fpSaved')).includes('a custom payload') && (await o.cfg()).payloadFrom === '', T + 'changed in the editor and saved: shown as custom, the note is gone');

    // ================================================= Test page: one full pass
    await tab(page, 'test');
    await page.waitForFunction(() => document.getElementById('rfPay').options.length > 3);
    ok((await text(page, '#rfPayFull')) === 'Play full payload once' && (await page.locator('#rfPayGo, #rfSec, #payRfGo, #payRfSec').count()) === 0, T + 'Test page: "Play full payload once"; no timed test, no time field');
    await page.selectOption('#rfPay', 'saved:p04');
    await page.waitForFunction(() => !document.getElementById('rfPayFull').disabled);
    o.sent.length = 0;
    let seq = (await o.fox()).rfSeq;
    await page.click('#rfPayFull');
    await onAir(o);
    ok(o.tests().length === 1 && o.tests()[0] === `/api/test kind=payload&full=1&rf=1&ack=antenna-v1&seq=${seq}&src=saved%3Ap04`, T + 'one press: one request, without a time from the page');
    s = await o.fox();
    ok(s.test === 'payload' && s.testRf && s.rfRun === seq && s.rfPass > 75 && s.testLeft > s.rfPass && !('rfFullMax' in s) && !('rfMax' in s),
      T + 'the fox runs one full pass of more than a minute, with its own fault bound beyond it (' + s.rfPass + ' s pass, bound ' + s.testLeft + ' s)');
    await page.waitForFunction(() => document.getElementById('rfStatus').textContent.startsWith('TRANSMITTING: full payload, one pass, about '));
    ok(!(await page.isDisabled('#rfStop')) && (await page.isDisabled('#rfPayFull')), T + 'the page shows it, with STOP');
    await idle(o);
    s = await o.fox();
    ok(s.rfEnd === 'finished' && o.keeps() >= 2, T + 'it ends by itself when the payload is through: "finished"; the page reported in meanwhile');
    await page.waitForFunction(() => document.getElementById('rfDid').textContent.includes('sent to its end, once'));
    await sleep(2500);
    ok(o.tests().length === 1 && (await quiet(o)), T + 'one pass, and no second one by itself');
    // STOP from the editor while a full pass from the Test page runs
    await page.waitForFunction(() => !document.getElementById('rfPayFull').disabled);
    await page.click('#rfPayFull');
    await onAir(o);
    await tab(page, 'payload');
    await page.waitForFunction(() => document.getElementById('payRfStatus').textContent.startsWith('TRANSMITTING: full payload'));
    await page.click('#payRfStop');
    await idle(o);
    ok((await o.fox()).rfEnd === 'stopped', T + 'STOP in the Payload editor ends a full pass started on the Test page');
    await tab(page, 'test');
    await page.waitForFunction(() => document.getElementById('rfDid').textContent.includes('not sent to its end'));
    ok(true, T + '... and the page says it was not sent to its end');
    // a pass beyond the 10 minutes rc.15 allowed: accepted, with its own bound
    await page.selectOption('#rfPay', 'saved:p05');
    await page.waitForFunction(() => !document.getElementById('rfPayFull').disabled);
    let nTests = o.tests().length;
    await page.click('#rfPayFull');
    await onAir(o);
    s = await o.fox();
    ok(s.test === 'payload' && s.rfPass >= 900 && s.testLeft > s.rfPass && o.tests().length === nTests + 1,
      T + 'a pass of 15 minutes (refused by rc.15): accepted, no 10 minute cap (' + s.rfPass + ' s pass, bound ' + s.testLeft + ' s)');
    await page.click('#rfStop');
    await idle(o);
    ok((await o.fox()).rfEnd === 'stopped', T + '... and STOP ends it');
    // a time from the page is refused, for a payload and for a message
    for (const body of ['kind=payload&src=saved%3Ap04&sec=20', 'kind=cwmsg1&sec=20', 'kind=payload&src=saved%3Ap04&full=1&sec=20']) {
      const s0 = await o.fox();
      const r0 = await o.ctx.request.post(A + '/api/test', { headers: { 'X-Fox-Token': s0.token, Origin: A }, data: body + '&rf=1&ack=antenna-v1&seq=' + s0.rfSeq });
      const j0 = await r0.json();
      ok(r0.status() === 422 && /time from the page were removed in firmware 2\.0\.0-rc\.16/.test(j0.error) && (await quiet(o)), T + '"' + body + '" (what the rc.15 page sent): refused, nothing started');
    }
    // ============================================ the editor: one full pass
    await tab(page, 'payload');
    await page.click('#modeAdv');
    const long = 'cwmsg1\nwait 40\nid\nwait 35\ncwmsg1';
    await page.fill('#payload', long);
    await page.waitForFunction(() => document.getElementById('payRfMsg').textContent.startsWith('Save payload first'));
    ok(await page.isDisabled('#payRfFull'), T + 'editor with unsaved changes: the button is off, "Save payload first"');
    acts = o.acts().length;
    await page.evaluate(() => { const b = document.getElementById('payRfFull'); b.disabled = false; b.click(); });
    await sleep(400);
    ok(o.acts().length === acts && (await quiet(o)), T + '... forced: no request, nothing transmitted, nothing saved');
    await page.waitForFunction(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
    await page.click('#save');
    await page.waitForFunction(() => document.getElementById('savebar').hidden);
    ok(await quiet(o), T + 'saving started nothing');
    await page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
    seq = (await o.fox()).rfSeq;
    nTests = o.tests().length;
    await page.click('#payRfFull');
    await onAir(o);
    ok(o.tests().length === nTests + 1 && o.tests()[nTests] === `/api/test kind=payload&src=stored&sum=${fnv(long)}&full=1&rf=1&ack=antenna-v1&seq=${seq}`, T + 'Play full payload once in the editor: the saved payload, named by its text, no time from the page');
    s = await o.fox();
    ok(s.test === 'payload' && s.rfPass > 75 && s.testLeft > 80, T + 'a full pass of more than a minute');
    await idle(o);
    ok((await o.fox()).rfEnd === 'finished', T + 'played to its end');
    await page.waitForFunction(() => document.getElementById('payRfMsg').textContent.includes('sent to its end, once'));
    ok(true, T + 'the editor says so');
    // the page goes away during a full pass
    await tab(page, 'test');
    await page.selectOption('#rfPay', 'saved:p07');
    await page.waitForFunction(() => !document.getElementById('rfPayFull').disabled);
    await page.click('#rfPayFull');
    await onAir(o);
    const req = await browser.newContext();
    await o.ctx.close();
    let end = '';
    for (let i = 0; i < 80 && !end; i++) {
      const st = await (await req.request.get(A + '/api/state')).json();
      if (!st.rfOn && !st.test) end = st.rfEnd;
      else await sleep(100);
    }
    ok(end.includes('no longer reported in'), T + 'the page is closed during a full pass: the fox ends it within its 5 s');
    await req.close();
  }

  // ====================================== hard-inhibit: a setting, never a test
  let o = await open(U(pc), false);
  let page = o.page;
  await tab(page, 'setup');
  await page.waitForFunction(() => document.getElementById('fpSel').options.length > 3);
  ok((await pick(o, 'saved:p01')) === 200 && (await o.cfg()).payload.startsWith('repeat 2'), 'hard-inhibit firmware: the field payload can be chosen (a setting)');
  await tab(page, 'payload');
  ok((await page.isHidden('#payRf')) && (await page.isHidden('#payRfFull')), 'hard-inhibit firmware: no "Play full payload once" in the editor');
  await tab(page, 'test');
  ok((await page.isHidden('#rfBox')) && (await page.isHidden('#rfPayFull')), 'hard-inhibit firmware: none on the Test page');
  let r = await o.call('POST', '/api/test', 'kind=payload&src=saved:p04&full=1&rf=1&ack=antenna-v1&seq=0');
  let s = await o.fox();
  ok(r.status() === 403 && !s.rfOn && s.test === '', 'asked for directly: refused');
  ok((await o.call('POST', '/api/restart')).status() === 200, 'restart');
  await sleep(500);
  s = await o.fox();
  ok(s.rf === 'inhibit' && !s.rfOn && s.payloadSum === fnv('repeat 2\ncwmsg2\nwait 1\nend\nid'), 'after the restart it has the chosen payload loaded and still cannot transmit');
  await o.ctx.close();

  // ============================ regular firmware on USB: saved, loaded, silent
  o = await open(U(pd));
  page = o.page;
  await tab(page, 'setup');
  await page.waitForFunction(() => document.getElementById('fpSel').options.length > 3);
  ok((await pick(o, 'saved:p04')) === 200, 'regular firmware: the field payload is chosen');
  ok((await o.call('POST', '/api/restart')).status() === 200, 'restart');
  await page.waitForFunction(() => document.getElementById('fpRun').textContent.includes('also the payload the fox has loaded now'), null, { timeout: 15000 });
  for (let i = 0; i < 20; i++) {
    s = await o.fox();
    assert.ok(!s.rfOn && s.test === '', 'silent');
    await sleep(100);
  }
  ok(s.rf === 'usb' && s.payloadSum === fnv('cwmsg1\nwait 40\nid\nwait 35\ncwmsg1') && o.tests().length === 0, 'with the computer attached it stays held off: choosing, saving and restarting transmitted nothing');
  await o.ctx.close();

  assert.deepStrictEqual(errs, [], 'no script errors');
  await browser.close();
  console.log(n + ' field payload and full pass browser checks passed');
})().catch(e => { console.error('FAIL ' + (e && e.message)); process.exit(1); });
