// The 2 m TX frequency offset (a setting; the frequency test that went with
// it was removed in 2.0.0-rc.16) and the payload editor's "Transmit this
// payload", on the real page against the simulator (the real API, the real
// RF policy on real time).
//   FOXSIM_SAVED=1 FOXSIM_WPM=5 foxsim 2m <A> rfbench
//   FOXSIM_SAVED=1 FOXSIM_WPM=5 foxsim 80m <B> rfbench        foxsim 2m <C> inhibit
//   NODE_PATH=... node test/host/browser_freq.js <A> <B> <C>
// FOXSIM_WPM=5: a payload takes long enough to look at it and to stop it.
const { chromium } = require('playwright-core');
const assert = require('assert');

(async () => {
  const [pa, pb, pc] = process.argv.slice(2);
  const A = `http://127.0.0.1:${pa}`, B = `http://127.0.0.1:${pb}`, C = `http://127.0.0.1:${pc}`;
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
    const ctx = await browser.newContext({ viewport: { width: 1100, height: 1200 } });
    const page = await ctx.newPage();
    page.on('pageerror', e => errs.push('pageerror ' + e.message));
    const sent = [];
    page.on('request', r => { if (r.method() !== 'GET') sent.push(new URL(r.url()).pathname + ' ' + (r.postData() || '')); });
    await page.goto(base + '/');
    await page.waitForFunction(() => document.getElementById('rf').textContent.startsWith('RF'));
    if (ack && !(await page.isHidden('#antModal'))) await page.click('#antOk');
    const tests = () => sent.filter(p => p.startsWith('/api/test '));
    return { ctx, page, sent, tests, keeps: () => sent.filter(p => p.startsWith('/api/test/keep')).length,
      fox: async () => (await ctx.request.get(base + '/api/state')).json(), base };
  };
  const text = (page, sel) => page.textContent(sel);
  const idle = async o => {
    for (let i = 0; i < 120; i++) { if (!(await o.fox()).rfOn && !(await o.fox()).test) return; await sleep(100); }
    throw new Error('still on');
  };
  const onAir = async o => {
    for (let i = 0; i < 50; i++) { if ((await o.fox()).rfOn) return; await sleep(100); }
    throw new Error('not on');
  };
  const tab = (page, t) => page.click('[data-tab=' + t + ']');
  const setPayload = async (page, t) => { await tab(page, 'payload'); await page.click('#modeAdv'); await page.fill('#payload', t); };
  const save = async page => {
    await page.waitForFunction(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
    const done = page.waitForResponse(r => new URL(r.url()).pathname === '/api/config' && r.request().method() === 'POST');
    await page.click('#save');
    const r = await done;
    await page.waitForFunction(() => document.getElementById('savebar').hidden);
    return r.status();
  };

  // =================================================== 2 m: the offset setting
  let o = await open(A);
  let { page } = o;
  let s = await o.fox();
  ok(s.tx.nominal === '145.450000' && s.tx.offsetHz === -520 && s.tx.setpoint === '145.449480' && s.tx.applies && s.freq === '145.450',
    'the fox: channel 145.450, default correction -520 Hz, chip asked for 145.449480 MHz');
  await tab(page, 'setup');
  await page.waitForFunction(() => document.getElementById('txOffsetHz').value !== '');
  ok((await page.inputValue('#txOffsetHz')) === '-520' && (await page.isVisible('#txOffsetHz')), 'Setup, Radio: "TX frequency offset (Hz)" shows -520');
  ok((await page.textContent('label:has(#txOffsetHz)')).includes('TX frequency offset (Hz)'), 'the field is labelled');
  let info = await text(page, '#txInfo');
  ok(info.includes('-520 Hz') && info.includes('145.449480') && info.includes('145.450000') && info.includes('not a measured frequency'), 'what is in use is said, as a setting and not a measurement');
  ok((await page.inputValue('#fmFreq')) === '145.450', 'the channel is shown as set');
  for (const bad of ['5001', '-5001', 'abc', '12.5']) {
    await page.fill('#txOffsetHz', bad);
    await page.waitForFunction(() => document.querySelector('[data-issue=txOffsetHz]').textContent !== '');
    ok((await page.isDisabled('#save')) && (await page.getAttribute('#txOffsetHz', 'class') || '').includes('bad'), `offset "${bad}": the reason is shown and it cannot be saved`);
  }
  await page.fill('#txOffsetHz', '-520');
  await page.waitForFunction(() => document.getElementById('savebar').hidden);
  // the band edge
  await page.fill('#fmFreq', '144.000');
  await page.waitForFunction(() => document.querySelector('[data-issue=txOffsetHz]').textContent.includes('outside the 2 m band'));
  ok(await page.isDisabled('#save'), '144.000 MHz with -520 Hz: refused when saving (outside the band), nothing is clipped');
  await page.fill('#fmFreq', '145.450');
  await page.waitForFunction(() => document.getElementById('savebar').hidden);
  // explicit 0, saved; in use only after a restart
  await page.fill('#txOffsetHz', '0');
  ok((await save(page)) === 200, 'offset 0 saved');
  s = await o.fox();
  ok(s.tx.offsetHz === -520 && s.tx.setpoint === '145.449480' && !s.rfOn && s.test === '' && s.restartNeeded, 'saving retunes nothing and transmits nothing: the fox still uses what it started with');
  await page.waitForFunction(() => document.getElementById('txInfo').textContent.includes('value in the field (0 Hz)'));
  ok(true, 'the page says the saved value waits for a restart');
  let cfg = await (await o.ctx.request.get(A + '/api/config')).json();
  ok(cfg.cfg.txOffsetHz === '0' && cfg.text.includes('\ntxOffsetHz: 0\n') && cfg.cfg.fmFreq === '145.450', 'config.txt holds txOffsetHz: 0; the channel is untouched');
  await page.reload();
  await page.waitForFunction(() => document.getElementById('rf').textContent.startsWith('RF'));
  await tab(page, 'setup');
  await page.waitForFunction(() => document.getElementById('txOffsetHz').value !== '');
  ok((await page.inputValue('#txOffsetHz')) === '0', 'after a reload the field shows the saved 0');
  for (const v of ['+250', '-5000', '5000', '-520']) {
    await page.fill('#txOffsetHz', v);
    ok((await save(page)) === 200, `offset ${v} saved`);
    cfg = await (await o.ctx.request.get(A + '/api/config')).json();
    ok(cfg.cfg.txOffsetHz === v, `... and read back as ${v}`);
  }
  ok(o.tests().length === 0 && !o.sent.some(p => p.startsWith('/api/test')), 'typing and saving the offset asked for no test of any kind');

  // ================================= 2 m: the frequency test is gone (rc.16)
  await tab(page, 'test');
  await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length === 5);
  ok((await page.locator('#rfFreqGo, #rfFreqWhat, [data-rftest=freqtest]').count()) === 0 && !/Test frequency/.test(await text(page, '#p-test')), 'Test page: no frequency test');
  ok(/To measure, transmit the callsign or a message/.test(await text(page, '#p-setup')) && !/Test frequency/.test(await text(page, '#p-setup')), 'Setup says how to measure now: with the callsign or a message');
  // looking around starts nothing
  await page.selectOption('#rfPay', 'saved:p01');
  await tab(page, 'status'); await tab(page, 'payload'); await tab(page, 'test');
  ok(o.tests().length === 0 && !(await o.fox()).rfOn, 'opening pages and choosing: no request for a test');
  // what the page of 2.0.0-rc.14 and rc.15 sent for it: refused by name, nothing started
  s = await o.fox();
  for (const body of ['kind=freqtest', 'kind=freqtest&sec=30', 'kind=freqtest&full=1']) {
    const s0 = await o.fox();
    const r0 = await o.ctx.request.post(A + '/api/test', { headers: { 'X-Fox-Token': s0.token, Origin: A }, data: body + '&rf=1&ack=antenna-v1&seq=' + s0.rfSeq });
    const j0 = await r0.json();
    const s1 = await o.fox();
    ok(r0.status() === 422 && /frequency test was removed in firmware 2\.0\.0-rc\.16/.test(j0.error) && !s1.rfOn && s1.test === '' && s1.tx.offsetHz === s0.tx.offsetHz, '"' + body + '": ' + j0.error);
  }
  // the offset is still what a transmission uses: said in the status while the callsign is sent
  await sleep(2300); // (the page picks up the number the refusals left)
  await page.click('[data-rftest=id]');
  await onAir(o);
  s = await o.fox();
  ok(s.test === 'id' && s.tx.setpoint === '145.449480' && s.tx.offsetHz === -520 && s.txFreq === '145.4500', 'the callsign is transmitted on the channel with the correction in use (chip asked for ' + s.tx.setpoint + ' MHz)');
  await page.click('#rfStop');
  await idle(o);
  await o.ctx.close();
  // not acknowledged: nothing can be pressed
  o = await open(A, false);
  page = o.page;
  ok(!(await page.isHidden('#antModal')), 'a new browser session: the antenna message is shown again');
  ok(await page.evaluate(() => Array.from(document.querySelectorAll('[data-rftest]')).every(b => b.disabled) && document.getElementById('payRfFull').disabled), 'until it is acknowledged no transmit button can be used');
  await page.evaluate(() => { const b = document.querySelector('[data-rftest=id]'); b.disabled = false; b.click(); document.getElementById('payRfFull').disabled = false; document.getElementById('payRfFull').click(); });
  await sleep(400);
  ok(o.tests().length === 0 && !(await o.fox()).rfOn, '... even when forced: nothing is sent');
  await page.click('#antOk');

  // =================================== the payload editor: Transmit this payload
  await tab(page, 'payload');
  await page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
  ok((await page.isVisible('#payRfFull')) && (await text(page, '#payRfFull')) === 'Play full payload once' && (await page.locator('#payRfGo, #payRfSec, #payRf input').count()) === 0, 'Payload page: "Play full payload once", with STOP; no timed test and no time field');
  cfg = await (await o.ctx.request.get(A + '/api/config')).json();
  const first = cfg.cfg.payload;
  seq = (await o.fox()).rfSeq;
  await page.click('#payRfFull');
  await onAir(o);
  ok(o.tests().length === 1 && o.tests()[0] === `/api/test kind=payload&src=stored&sum=${fnv(first.trim())}&full=1&rf=1&ack=antenna-v1&seq=${seq}`, 'one press: the saved payload, named by its text, no time, with the warning and the number');
  s = await o.fox();
  ok(s.test === 'payload' && s.testRf && s.rfRun === seq, 'the fox runs it as an RF test');
  await page.waitForFunction(() => document.getElementById('payRfStatus').textContent.startsWith('TRANSMITTING: full payload'));
  ok(!(await page.isDisabled('#payRfStop')) && (await page.isDisabled('#payRfFull')), 'the editor shows it transmitting, with STOP next to it');
  await tab(page, 'test');
  ok((await text(page, '#rfStatus')).startsWith('TRANSMITTING: full payload') && !(await page.isDisabled('#rfStop')), 'the Test page shows the same test');
  await tab(page, 'payload');
  await sleep(1300);
  ok(o.keeps() >= 1, 'the page reports in for it');
  await page.click('#payRfStop');
  await idle(o);
  ok((await o.fox()).rfEnd.includes('stopped'), 'STOP in the editor ends it');
  await page.waitForFunction(() => document.getElementById('payRfStatus').textContent === 'TX off' && document.getElementById('payRfMsg').textContent.includes('Last RF test'));
  ok(true, 'the editor shows how it ended');
  // unsaved text: nothing is transmitted, nothing is saved by itself
  const next = 'signal\ncwmsg2\nwait 1\nid';
  await setPayload(page, next);
  await page.waitForFunction(() => document.getElementById('payRfMsg').textContent.startsWith('Save payload first'));
  ok(await page.isDisabled('#payRfFull'), 'with unsaved changes: "Save payload first", the button is off');
  const acts = () => o.sent.filter(p => !p.startsWith('/api/config/validate ')).length; // (checking what is typed is not an action)
  let before = acts();
  await page.evaluate(() => { const b = document.getElementById('payRfFull'); b.disabled = false; b.click(); });
  await sleep(500);
  cfg = await (await o.ctx.request.get(A + '/api/config')).json();
  ok(acts() === before && !(await o.fox()).rfOn && cfg.cfg.payload === first, '... even when forced: no request, no RF, and the fox still has the old payload');
  // saving is its own step and starts nothing
  ok((await save(page)) === 200, 'the payload is saved');
  await sleep(600);
  s = await o.fox();
  ok(o.tests().length === 1 && !s.rfOn && s.test === '', 'saving started no test');
  await page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
  seq = (await o.fox()).rfSeq;
  await page.click('#payRfFull');
  await onAir(o);
  ok(o.tests().length === 2 && o.tests()[1] === `/api/test kind=payload&src=stored&sum=${fnv(next)}&full=1&rf=1&ack=antenna-v1&seq=${seq}`, 'then a separate press transmits the payload just saved');
  await page.click('#payRfStop');
  await idle(o);
  // a page that still shows an older saved text cannot switch the target
  const old = await open(A);
  await tab(old.page, 'payload');
  await old.page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
  const third = 'signal\ncwmsg3\nid';
  await setPayload(page, third);
  ok((await save(page)) === 200, 'another page saves another payload');
  await old.page.click('#payRfFull');
  await old.page.waitForFunction(() => document.getElementById('payRfMsg').textContent.includes('Not started, nothing was transmitted'));
  ok((await text(old.page, '#payRfMsg')).includes('save it first') && !(await o.fox()).rfOn && old.tests().length === 1, 'the page with the older text: refused by the fox, nothing transmitted, not sent again');
  await old.ctx.close();
  // a saved payload an RF test cannot send: the fox's reason, nothing sent
  await setPayload(page, 'signal\ncwmsg1\nfreq 145.500\nid');
  ok((await save(page)) === 200, 'a payload with a "freq" step is saved');
  await page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
  await page.click('#payRfFull');
  await page.waitForFunction(() => document.getElementById('payRfMsg').textContent.includes('Not started, nothing was transmitted'));
  ok((await text(page, '#payRfMsg')).includes('does not change the frequency') && !(await o.fox()).rfOn, 'refused with the reason the Test page gives; nothing transmitted');
  await setPayload(page, 'signal\nplay gone.wav\nid');
  await sleep(700);
  if (!(await page.isDisabled('#save'))) {
    await save(page);
    await page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
    await page.click('#payRfFull');
    await page.waitForFunction(() => document.getElementById('payRfMsg').textContent.includes('Not started, nothing was transmitted'));
    ok(!(await o.fox()).rfOn, 'an audio file that is not on the fox: refused, nothing transmitted');
  } else ok(await page.isDisabled('#payRfFull'), 'an audio file that is not on the fox cannot even be saved; the button stays off');
  await setPayload(page, 'signal\nplay nokia.rtttl\nid');
  ok((await save(page)) === 200, 'a payload with a tune that is on the fox is saved');
  await page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
  await page.click('#payRfFull');
  await onAir(o);
  ok((await o.fox()).test === 'payload', '... and transmitted from the editor');
  await page.click('#payRfStop');
  await idle(o);
  // the Test page as before
  await tab(page, 'test');
  await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length === 5);
  await page.selectOption('#rfPay', 'saved:p01');
  seq = (await o.fox()).rfSeq;
  before = o.tests().length;
  await page.click('#rfPayFull');
  await onAir(o);
  ok(o.tests()[before] === `/api/test kind=payload&full=1&rf=1&ack=antenna-v1&seq=${seq}&src=saved%3Ap01`, 'the Test page\'s payload list starts its payload as before');
  await page.click('#rfStop');
  await idle(o);
  await page.click('[data-rftest=id]');
  await onAir(o);
  await page.click('#rfStop');
  await idle(o);
  ok(true, 'callsign test and STOP as before');
  await o.ctx.close();

  // ======================================================= 80 m: none of it
  o = await open(B);
  page = o.page;
  s = await o.fox();
  ok(s.tx.applies === false && s.tx.offsetHz === 0 && s.tx.setpoint === '3.580000', '80 m: no correction, the chip is asked for the channel itself');
  await tab(page, 'setup');
  await page.waitForFunction(() => document.getElementById('fmFreq').value !== '');
  ok((await page.isHidden('#txOffsetHz')) && (await text(page, '#txInfo')) === '', '80 m: no offset field');
  await tab(page, 'test');
  await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length === 5);
  ok((await page.locator('#rfFreqGo').count()) === 0, '80 m: no frequency test button');
  s = await o.fox();
  let r = await o.ctx.request.post(B + '/api/test', { headers: { 'X-Fox-Token': s.token, Origin: B }, data: 'kind=freqtest&rf=1&ack=antenna-v1&seq=' + s.rfSeq });
  ok(r.status() === 422 && !(await o.fox()).rfOn, '80 m: asked for directly, the fox refuses');
  // saving on 80 m leaves the file without the key
  await tab(page, 'setup');
  await page.fill('#cwWPM', '20');
  ok((await save(page)) === 200, '80 m: a setting is saved');
  cfg = await (await o.ctx.request.get(B + '/api/config')).json();
  ok(!cfg.text.includes('txOffsetHz') && cfg.cfg.fmFreq === '3.580', '80 m: config.txt has no txOffsetHz line');
  // the editor's button is there on 80 m too (keyed CW)
  await tab(page, 'payload');
  await page.waitForFunction(() => !document.getElementById('payRfFull').disabled);
  await page.click('#payRfFull');
  await onAir(o);
  await page.click('#payRfStop');
  await idle(o);
  ok(o.tests().length === 1 && o.tests()[0].includes('src=stored'), '80 m: the editor transmits its saved payload, and STOP ends it');
  await o.ctx.close();

  // ============================================ hard-inhibit: nothing to press
  o = await open(C, false);
  page = o.page;
  await tab(page, 'payload');
  ok((await page.isHidden('#payRf')) && (await page.isHidden('#antModal')), 'hard-inhibit firmware: no "Transmit this payload"');
  await tab(page, 'test');
  ok((await page.isHidden('#rfBox')) && (await page.locator('#rfFreqGo').count()) === 0, 'hard-inhibit firmware: no RF test panel');
  await tab(page, 'setup');
  await page.waitForFunction(() => document.getElementById('txOffsetHz').value !== '');
  ok((await page.inputValue('#txOffsetHz')) === '-520', 'the offset setting itself is there (it is a setting)');
  s = await o.fox();
  r = await o.ctx.request.post(C + '/api/test', { headers: { 'X-Fox-Token': s.token, Origin: C }, data: 'kind=freqtest&rf=1&ack=antenna-v1&seq=0' });
  ok(r.status() === 403 && !(await o.fox()).rfOn, 'asked for directly: refused');
  await o.ctx.close();

  assert.deepStrictEqual(errs, [], 'no script errors');
  await browser.close();
  console.log(n + ' frequency and editor browser checks passed');
})().catch(e => { console.error('FAIL ' + (e && e.message)); process.exit(1); });
