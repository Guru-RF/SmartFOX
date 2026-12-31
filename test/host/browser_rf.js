// Browser test of the Test page (the RF test panel), the antenna message,
// the automatic clock, and the address and the names of the fox, on the real page
// against:
//   foxsim 2m  <A> rfbench   2 m, manual-RF bench firmware
//   foxsim 2m  <B>           2 m, regular firmware (a computer holds its own transmitting off)
//   foxsim 80m <C> rfbench   80 m, manual-RF bench firmware
//   foxsim 2m  <D> inhibit   2 m, hard-inhibit bench firmware (cannot transmit)
//   foxsim 80m <E>           80 m, regular firmware
// A, B, C and E started with FOXSIM_SAVED=1 (two saved payloads); all with
// FOXSIM_WPM=5: since 2.0.0-rc.16 a test ends when what it sends is through,
// and at 5 wpm that leaves time to look at it.
//   NODE_PATH=<dir with playwright-core> node test/host/browser_rf.js <A> <B> <C> <D> <E> [screenshot dir]
// The simulator has no radio: "rfOn" is what the real RF policy
// (src/rfpolicy.cpp), which the simulator runs on real time, would allow,
// and a payload test is compiled by the real compiler (src/rfprogram.cpp).
// The fox's address, 10.73.80.1, and every ".local" name lead to the simulators
// inside this browser only (nothing changes in the computer's network). Without a
// port, the address is simulator A, and a name is "another machine" (below).
const { chromium } = require('playwright-core');
const assert = require('assert');
const http = require('http');
const net = require('net');
const crypto = require('crypto');
const fs = require('fs');
const path = require('path');

(async () => {
  const [pa, pb, pc, pd, pe, shots] = process.argv.slice(2);
  // Another machine on the network that answers for a ".local" name: with a page of its
  // own at /strange, and with the fox's address for everything after it. Here it passes
  // that on to simulator A, byte for byte: the name in the request stays.
  const other = net.createServer(c => c.once('data', d => {
    c.on('error', () => {});
    if (/^GET \/strange /.test(d.toString('latin1'))) return void c.end('HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n<!doctype html><title>not the fox</title>');
    const fox = net.connect(+pa, '127.0.0.1');
    fox.on('error', () => c.destroy());
    fox.write(d);
    c.pipe(fox);
    fox.pipe(c);
  }));
  await new Promise(r => other.listen(0, '127.0.0.1', r));
  const browser = await chromium.launch({ executablePath: process.env.CHROME || '/usr/bin/chromium', headless: true,
    args: [`--host-resolver-rules=MAP 10.73.80.1:80 127.0.0.1:${pa}, MAP 10.73.80.1 127.0.0.1, MAP *.local:80 127.0.0.1:${other.address().port}, MAP *.local 127.0.0.1`] });
  const errs = [];
  let posts = [], page = null, ctx = null, n = 0;
  const hook = p => {
    // 'Failed to load resource' and 'Access to fetch' are refusals this test provokes on purpose.
    p.on('console', m => { if (m.type() === 'error' && !m.text().startsWith('Failed to load resource') && !m.text().startsWith('Access to fetch')) errs.push(m.text()); });
    p.on('pageerror', e => errs.push('pageerror ' + e.message));
    p.on('request', r => { if (r.method() !== 'GET') posts.push(new URL(r.url()).pathname + ' ' + (r.postData() || '')); });
  };
  // A new browser session: nothing stored, the antenna message not yet read.
  const session = async init => {
    if (ctx) await ctx.close();
    ctx = await browser.newContext({ viewport: { width: 1100, height: 1000 } });
    if (init) await ctx.addInitScript(init);
    page = await ctx.newPage();
    hook(page);
    posts = [];
  };
  const text = id => page.textContent(id);
  const wait = (fn, arg) => page.waitForFunction(fn, arg, { timeout: 10000 });
  const sleep = ms => new Promise(r => setTimeout(r, ms));
  const ok = (cond, what) => { n++; assert.ok(cond, what); console.log('ok   ' + what); };
  const state = () => page.evaluate(() => fetch('/api/state', { cache: 'no-store' }).then(r => r.json()));
  const testPosts = () => posts.filter(p => p.startsWith('/api/test '));
  const rfPosts = () => posts.filter(p => p.includes('rf=1'));
  const timePosts = () => posts.filter(p => p.startsWith('/api/time'));
  const keeps = () => posts.filter(p => p.startsWith('/api/test/keep')).length;
  const loaded = () => wait(() => document.getElementById('band').textContent !== '' && document.getElementById('fmFreq').value !== '');
  const enabledRf = () => page.locator('[data-rftest]:not([disabled])').count();
  // callsign, three messages, one full pass of a payload (2.0.0-rc.16: no
  // timed tests, no frequency test)
  const nRf = () => 5;
  const modalOpen = () => page.isVisible('#antModal');
  const waitOff = async () => {
    for (let i = 0; i < 150; i++) {
      if (!(await state()).rfOn) return;
      await sleep(100);
    }
    throw new Error('RF still on after 15 s');
  };
  const direct = (body, tok) => page.evaluate(([b, t]) => fetch('/api/test', { method: 'POST', headers: t ? { 'X-Fox-Token': t } : {}, body: b })
    .then(r => r.text().then(x => [r.status, x])), [body, tok]);
  const direct2 = (path, tok) => page.evaluate(([p, t]) => fetch(p, { method: 'POST', headers: { 'X-Fox-Token': t }, body: '' }).then(r => r.status), [path, tok]);
  const onAir = () => wait(() => document.getElementById('rf').textContent.includes('RF TEST'));

  // The whole panel on one fox. o: { manual, is80, tag }
  const suite = async (url, o) => {
    const T = o.tag + ': ';
    const idle = o.manual ? 'manual' : 'usb';
    await session();

    // ---------------- the antenna message, once per fox and browser session
    await page.goto(url);
    await wait(() => document.getElementById('band').textContent !== '');
    await wait(() => !document.getElementById('antModal').hidden);
    let st = await state();
    ok(st.rfCap === true && st.rfManual === o.manual && st.rf === idle && st.rfOn === false, T + 'idle: RF off, state "' + idle + '"');
    ok(await modalOpen(), T + 'opening the page shows the antenna message');
    ok((await text('#antText')) === 'Connect a suitable antenna before transmitting. On a bench, use a correctly rated 50 Ω dummy load instead.', T + 'it says: antenna, or a rated 50 Ω dummy load on a bench');
    ok(await page.evaluate(() => {
      const b = document.querySelector('#antModal [role=alertdialog]');
      return !!b && b.getAttribute('aria-modal') === 'true' && document.getElementById(b.getAttribute('aria-labelledby')).textContent === 'Before you transmit' &&
        b.getAttribute('aria-describedby') === 'antText' && document.activeElement.id === 'antOk' &&
        ['header', 'nav', 'main', 'footer'].every(t => document.querySelector(t).inert === true);
    }), T + 'it is a labelled modal dialog, the keyboard is on its button, the page behind is inert');
    if (shots) await page.screenshot({ path: shots + '/test-modal-' + o.tag.replace(/[ ,]+/g, '-') + '.png' });
    await page.keyboard.press('Tab');
    await page.keyboard.press('Shift+Tab');
    await page.keyboard.press('Escape');
    ok((await modalOpen()) && (await page.evaluate(() => document.activeElement.id)) === 'antOk', T + 'Tab and Escape leave it open, with the keyboard inside');
    await sleep(2600);
    st = await state();
    ok(testPosts().length === 0 && keeps() === 0 && st.rfOn === false && st.test === '', T + 'the open message: no test asked for, RF off');
    // ---------------- the clock was set by itself, once
    ok(timePosts().length === 1 && /^\/api\/time epoch=\d{10}&auto=1$/.test(timePosts()[0]), T + 'the page sent the computer\'s time once when it opened');
    ok(Math.abs(st.epoch - Date.now() / 1000) <= 3 && (await text('#clockMsg')) === 'Set from this computer when the page opened.', T + 'the fox\'s clock is right and the page says how');
    ok(st.rf === idle && st.rfOn === false && st.test === '', T + 'setting the clock started nothing');
    // ---------------- acknowledging
    const sentBefore = posts.length;
    await page.keyboard.press('Enter');
    await wait(() => document.getElementById('antModal').hidden);
    await sleep(300);
    ok(posts.length === sentBefore, T + 'acknowledging sends nothing to the fox');
    ok(await page.evaluate(() => ['header', 'nav', 'main', 'footer'].every(t => document.querySelector(t).inert === false) && document.activeElement !== document.body),
      T + 'the page is usable again and the keyboard is back on it');
    ok(await page.evaluate(c => Object.keys(localStorage).length === 0 && Object.keys(sessionStorage).length === 1 && sessionStorage.getItem('smartfox.antenna.v1.' + c) === '1', st.chip),
      T + 'kept: one note for this fox, this browser session only');
    await page.click('[data-tab=test]');
    await wait(() => document.querySelectorAll('#rfPay option').length > 0);
    st = await state();
    ok(st.rfOn === false && testPosts().length === 0, T + 'acknowledged and on the Test page: still nothing asked for, RF off');

    // ---------------- the tab icon: the project site's favicon.ico, from the fox itself
    {
      const want = crypto.createHash('sha256').update(fs.readFileSync(path.join(__dirname, '../../web/favicon.ico'))).digest('hex');
      // (hashed here: a page on plain http has no crypto.subtle)
      const got = await page.evaluate(() => fetch('/favicon.ico').then(r => r.arrayBuffer().then(b =>
        [r.status, r.headers.get('content-type'), r.headers.get('cache-control'), r.headers.get('etag'), Array.from(new Uint8Array(b))])));
      got[4] = crypto.createHash('sha256').update(Buffer.from(got[4])).digest('hex');
      ok(got[0] === 200 && got[1] === 'image/x-icon' && got[2] === 'max-age=86400' && /^"[0-9a-f]{16}"$/.test(got[3]) && got[4] === want,
        T + 'GET /favicon.ico: 200, image/x-icon, cacheable, and byte for byte web/favicon.ico (sha256 ' + want.slice(0, 12) + '…)');
      if (process.env.SITE_FAVICON)
        ok(crypto.createHash('sha256').update(fs.readFileSync(process.env.SITE_FAVICON)).digest('hex') === want, T + '... which is the project site\'s public/favicon.ico, unchanged');
      ok(await page.evaluate(() => document.querySelector('link[rel=icon]').getAttribute('href') === '/favicon.ico' &&
        new Promise(res => { const i = new Image(); i.onload = () => res(i.naturalWidth > 0); i.onerror = () => res(false); i.src = '/favicon.ico'; })),
        T + 'the page names it as its icon and the browser can show it (allowed by the page\'s content policy)');
      const again = await page.evaluate(tag => fetch('/favicon.ico', { headers: { 'If-None-Match': tag }, cache: 'no-store' }).then(r => r.status), got[3]);
      ok(again === 304 || again === 200, T + 'a second request is answered from the cache or revalidated (' + again + ')');
    }

    // ---------------- the panel
    ok(await page.isVisible('#rfBox') && (await page.isHidden('#rfNo')), T + 'the RF test panel is there');
    ok((await page.locator('[data-test], #testStop, #testSec, #rfAck').count()) === 0 && !(await page.evaluate(() => document.getElementById('p-test').innerText)).includes('without RF'),
      T + 'no tests without RF on the page, and no tick box');
    const labels = await page.locator('[data-rftest]').allTextContents();
    ok(labels.join('|') === 'Transmit callsign|Transmit message 1|Transmit message 2|Transmit message 3|Play full payload once', T + 'the buttons, each labelled');
    ok((await page.locator('#rfFreqGo, #rfSec, #rfPayGo, #payRfGo, #payRfSec').count()) === 0, T + 'no frequency test, no timed test, no time field');
    ok((await text('#rfStatus')) === 'TX off' && (await page.isVisible('#rfStop')) && (await page.isDisabled('#rfStop')) && (await text('#rfStop')) === 'STOP', T + 'TX status and STOP are visible');
    ok((await text('#rfCall')) === 'ON6URE' && (await text('#rfM1')) === 'MOE' && (await text('#rfM2')) === 'VVV VVV TEST' && (await text('#rfM3')) === 'MOE MOI MOS MOH MO5',
      T + 'callsign and the three messages of the running configuration are shown (new defaults for 2 and 3)');
    ok((await text('#rfWho')) === (o.manual ? 'This bench firmware never transmits by itself.' : 'While a computer is on the USB cable the fox does not transmit by itself.') &&
      (await text('#rfFreq')) === (o.is80 ? '3.5800' : '145.4500'), T + 'it says what this firmware does and on which frequency a test transmits');
    ok((await enabledRf()) === nRf(o), T + 'after the message was read, the Transmit buttons can be pressed');
    const opts = await page.locator('#rfPay option').allTextContents();
    const groups = await page.locator('#rfPay optgroup').evaluateAll(g => g.map(x => x.label));
    ok(groups.join('|') === 'Running on this fox|Samples|Saved on this fox', T + 'payload choices: running, samples, saved');
    if (o.is80)
      ok(opts.join('|') === 'The payload this fox runs|Starter: message and callsign|CW loop|With a file|With a tune', T + '80 m choices (no audio sample; "play" is skipped there)');
    else
      ok(opts.join('|') === 'The payload this fox runs|Starter: message and callsign|Audio demo: RTTTL, WAV and MOD (cannot be sent in an RF test)|CW loop|With a file (cannot be sent in an RF test)|With a tune',
        T + '2 m choices: an audio file that is on the fox can be sent, one that is missing cannot');
    if (shots) await page.screenshot({ path: shots + '/test-panel-' + o.tag.replace(/[ ,]+/g, '-') + '.png', fullPage: true });

    // ---------------- choosing is inert
    let reqs = 0;
    const count = r => { if (!r.url().endsWith('/api/state')) reqs++; };
    page.on('request', count);
    const sent0 = posts.length;
    for (const v of await page.locator('#rfPay option').evaluateAll(x => x.map(e => e.value))) {
      await page.selectOption('#rfPay', v);
      await sleep(150);
    }
    page.off('request', count);
    st = await state();
    ok(reqs === 0 && posts.length === sent0 && st.rfOn === false && st.test === '', T + 'choosing payloads in the list sends nothing at all');
    if (!o.is80) {
      await page.selectOption('#rfPay', 'saved:p02');
      ok((await text('#rfPayWhy')).includes('cannot be sent in an RF test: step 2 ("play gone.wav"): that file is not on the fox\'s drive') && (await page.isDisabled('#rfPayFull')) && (await enabledRf()) === nRf(o) - 1,
        T + 'a payload with an audio file that is not there: the reason is shown, its Transmit button is off');
      await page.selectOption('#rfPay', 'saved:p03');
      ok(!(await page.isDisabled('#rfPayFull')) && (await text('#rfPayWhy')).startsWith('One pass of "With a tune"'), T + 'a payload with an audio file that is on the fox can be transmitted');
      {
        const s0 = await state();
        const [code] = await direct('kind=payload&src=saved%3Ap03&full=1&rf=1&ack=antenna-v1&seq=' + s0.rfSeq, s0.token);
        const s1 = await state();
        ok(code === 200 && s1.rfOn === true && s1.test === 'payload', T + '... and the fox starts it');
        await direct2('/api/test/stop', s0.token);
        for (let i = 0; i < 40 && (await state()).rfOn; i++) await new Promise(r => setTimeout(r, 100));
        ok((await state()).rfOn === false, T + '... and STOP ends it');
      }
      await page.selectOption('#rfPay', 'sample:audio-demo');
      ok((await page.isDisabled('#rfPayFull')) && (await text('#rfPayWhy')).includes('play demo.rtttl'), T + 'the audio demo likewise');
      // asked for directly: refused by the API, with the reason, before any RF
      for (const src of ['saved:p02', 'sample:audio-demo']) {
        const s0 = await state();
        const [code, body] = await direct('kind=payload&src=' + encodeURIComponent(src) + '&full=1&rf=1&ack=antenna-v1&seq=' + s0.rfSeq, s0.token);
        const s1 = await state();
        ok(code === 422 && body.includes('that file is not on the fox\'s drive') && s1.rfOn === false && s1.test === '', T + `direct request for an RF test of ${src}: refused with the reason, RF off`);
      }
    }
    for (const body of ['kind=text&full=1&rf=1&ack=antenna-v1&seq=%s&text=id', 'kind=led&full=1&rf=1&ack=antenna-v1&seq=%s', 'kind=id&full=1&rf=1&ack=dummy-load&seq=%s',
      'kind=id&full=1&rf=1&seq=%s', 'kind=payload&full=1&rf=1&ack=antenna-v1&seq=%s', 'kind=payload&src=editor&full=1&rf=1&ack=antenna-v1&seq=%s']) {
      const s0 = await state();
      const [code] = await direct(body.replace('%s', s0.rfSeq), s0.token);
      const s1 = await state();
      ok(code === 422 && s1.rfOn === false && s1.test === '' && s1.rf === idle, T + 'direct request "' + body.split('&seq')[0] + '": refused, RF off');
    }
    // the earlier API for a test without RF still never transmits
    {
      const s0 = await state();
      const [code] = await direct('kind=payload&sec=20', s0.token);
      await wait(() => document.getElementById('rfMsg').textContent.includes('A test without RF (payload) is running'));
      const s1 = await state();
      ok(code === 200 && s1.rfOn === false && s1.testRf === false && s1.test === 'payload' && (await text('#rfStatus')) === 'TX off' && (await enabledRf()) === 0,
        T + 'a test asked for without "rf" (the earlier API) runs without RF; the page shows it and offers no Transmit meanwhile');
      await page.click('#rfStop');
      await wait(() => document.getElementById('rfStop').disabled);
      ok((await state()).test === '', T + 'STOP ends it');
    }
    await page.selectOption('#rfPay', 'active');

    // ---------------- nothing else on the page transmits
    posts = [];
    await page.click('[data-tab=setup]');
    await page.fill('#cwWPM', '5'); // (slow: the tests below look at a callsign while it is sent)
    await page.check('#txEnable'); // a legacy "transmit by itself": no difference with a computer there
    await page.fill('#ardfSlot', '1');
    await wait(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
    await page.click('#save');
    await wait(() => document.getElementById('savebar').hidden);
    await page.click('[data-tab=status]');
    await page.click('#setClock');
    await wait(() => document.getElementById('clockMsg').textContent === 'Set from this computer.');
    await page.click('[data-tab=system]');
    await page.click('#restart');
    await page.click('#restart');
    await wait(() => document.getElementById('banner').textContent.includes('restarts'));
    for (const tab of ['status', 'setup', 'payload', 'test']) await page.click(`[data-tab=${tab}]`);
    await sleep(4500);
    st = await state();
    ok(st.rfOn === false && st.rf === idle && st.txEnable === true && rfPosts().length === 0 && keeps() === 0,
      T + 'saving (txEnable on, a slot), setting the clock, restarting, switching tabs, waiting: RF off, no RF request');
    await page.click('[data-tab=setup]');
    await page.uncheck('#txEnable');
    await page.fill('#ardfSlot', '0');
    await wait(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
    await page.click('#save');
    await wait(() => document.getElementById('savebar').hidden);
    await page.click('[data-tab=test]');
    await sleep(2300);
    posts = [];

    // ---------------- one press, one test
    await page.click('[data-rftest=id]');
    await onAir();
    st = await state();
    ok(st.rfOn === true && st.rf === 'rftest' && st.testRf === true && st.test === 'id', T + 'Transmit callsign: the RF test runs');
    ok(rfPosts().length === 1 && /^\/api\/test kind=id&full=1&rf=1&ack=antenna-v1&seq=\d+$/.test(rfPosts()[0]), T + 'exactly one request, with its number');
    ok((await enabledRf()) === 0 && !(await page.isDisabled('#rfStop')), T + 'Transmit is locked, STOP is live');
    ok((await text('#rfStatus')).startsWith('TRANSMITTING: callsign, ') && (await page.locator('#rfStatus.live').count()) === 1 && (await text('#rf')) === 'RF TEST: ON AIR',
      T + 'the page shows that it transmits, on the panel and in the header');
    if (shots) await page.screenshot({ path: shots + '/test-active-' + o.tag.replace(/[ ,]+/g, '-') + '.png', fullPage: true });
    const busy = await page.evaluate(t => Promise.all([
      fetch('/api/restart', { method: 'POST', headers: { 'X-Fox-Token': t }, body: '' }).then(r => r.status),
      fetch('/api/usbdisk', { method: 'POST', headers: { 'X-Fox-Token': t }, body: '' }).then(r => r.status),
      fetch('/api/time', { method: 'POST', headers: { 'X-Fox-Token': t }, body: 'epoch=1777000000' }).then(r => r.status),
      fetch('/api/config').then(r => r.status),
      fetch('/api/test/choices').then(r => r.status),
      fetch('/api/files').then(r => r.status),
      fetch('/api/state').then(r => r.status)]), st.token);
    ok(busy.join() === '409,409,409,409,409,409,200' && (await state()).rfOn === true, T + 'during an RF test: no restart, no drive, no clock, no drive access; the status is served');
    ok((await page.evaluate(() => fetch('/favicon.ico', { cache: 'no-store' }).then(r => r.status))) === 200, T + '... and the icon (from memory)');
    await wait(() => document.getElementById('rfDid').textContent.includes('This test (callsign): transmitter switched on for'));
    ok((await text('#rfDid')).includes(o.is80 ? 'The radio chip is not read back on 80 m, where the carrier is keyed.' : 'The radio chip\'s registers read "output on" (that is the chip\'s setting, not a measurement of RF).') && (await page.locator('#rfDid.hint').count()) === 1, T + 'the page says what the fox is doing for the test: carrier on, elements keyed, chip confirms');
    await sleep(2600);
    ok(keeps() >= 2 && rfPosts().length === 1, T + 'the page reports in about once a second and sends no second RF request');
    const replay = rfPosts()[0].split(' ')[1];
    ok((await direct(replay, st.token))[0] === 409, T + 'the same request sent again is refused');
    await page.click('#rfStop');
    await waitOff();
    await wait(() => document.getElementById('rfMsg').textContent.includes('Last RF test: stopped'));
    st = await state();
    ok(st.rfOn === false && st.rf === idle && st.test === '' && (await text('#rfStatus')) === 'TX off' && (await text('#rf')) === 'RF off', T + 'STOP: off, and shown as off');
    ok(st.rfLast.kind === 'id' && st.rfLast.started === true && st.rfLast.chip === (o.is80 ? 'keyed' : 'on') && st.rfLast.carrierMs > 2000 && (await text('#rfDid')).startsWith('That test (callsign): transmitter switched on for '),
      T + 'afterwards the status and the page keep what that test did');
    // ---------------- "the page says transmitting, nothing is heard": what the page shows for each case the fox can tell
    {
      const fake = async change => {
        await page.unroute('**/api/state').catch(() => {});
        await page.route('**/api/state', async route => {
          const resp = await route.fetch({ url: route.request().url().replace('10.73.80.1', '127.0.0.1') });
          const j = await resp.json();
          change(j);
          await route.fulfill({ response: resp, body: JSON.stringify(j) });
        });
      };
      await fake(j => { j.rfLast = { kind: 'cwmsg2', started: false, why: 'the radio chip did not confirm that its output is off', carrierMs: 0, carrierOns: 0, keyed: 0, chip: '', stat: -1 }; });
      await wait(() => document.getElementById('rfDid').textContent.includes('did not start it'));
      ok((await text('#rfDid')) === 'The fox accepted the test (message 2) and then did not start it: the radio chip did not confirm that its output is off. Nothing was transmitted.' &&
        (await page.locator('#rfDid.error').count()) === 1 && (await text('#rfStatus')) === 'TX off', T + 'accepted and then not started: said, with the reason, as a fault');
      await fake(j => { j.rfLast = { kind: 'cwmsg1', started: true, why: '', carrierMs: 4200, carrierOns: 1, keyed: 31, chip: 'off', stat: 17 }; });
      await wait(() => document.getElementById('rfDid').textContent.includes('NOT ON'));
      ok((await text('#rfDid')).includes('transmitter switched on for 4.2 s, 31 Morse elements keyed') && (await page.locator('#rfDid.error').count()) === 1, T + 'ran, but the chip said its output was not on: said as a fault');
      await fake(j => { j.rfLast = { kind: 'cwmsg3', started: true, why: '', carrierMs: 0, carrierOns: 0, keyed: 0, chip: '', stat: -1 }; });
      await wait(() => document.getElementById('rfDid').textContent.includes('never switched on'));
      ok((await page.locator('#rfDid.error').count()) === 1, T + 'ran and never switched the transmitter on (an empty message): said as a fault');
      await fake(j => { j.rfLast = { kind: 'cwmsg3', started: true, why: '', carrierMs: 900, carrierOns: 1, keyed: 4, chip: 'unread', stat: -1 }; });
      await wait(() => document.getElementById('rfDid').textContent.includes('did not answer'));
      ok((await page.locator('#rfDid.error').count()) === 1, T + 'the chip did not answer: said as a fault');
      // accepted, the transmitter not (yet) on: not called "transmitting"
      await fake(j => { j.testRf = true; j.test = 'cwmsg1'; j.rfOn = false; j.rf = 'usb'; j.rfLast = null; });
      await wait(() => document.getElementById('rfStatus').textContent === 'Accepted, not transmitting yet: message 1');
      ok((await page.locator('#rfStatus.live').count()) === 0 && (await text('#rf')) === 'RF off', T + 'a request the fox has accepted but is not transmitting for is not shown as transmitting');
      await page.unroute('**/api/state');
      await wait(() => document.getElementById('rfStatus').textContent === 'TX off' && document.getElementById('rfDid').textContent.startsWith('That test (callsign)'));
    }
    await sleep(2300); // the replay used a number up; the page picks up the current one
    ok((await enabledRf()) === nRf(o) && !(await modalOpen()), T + 'the next test needs one press again: no message, no tick');
    const k = keeps();
    await sleep(2300);
    ok(keeps() <= k + 1, T + 'the page stops reporting in when its test is over');
    ok((await direct(replay, st.token))[0] === 409 && (await state()).rfOn === false, T + 'the earlier request replayed after the test: refused');
    await sleep(2300);

    // ---------------- sent to its own end, with the page open and reporting in
    const t0 = Date.now();
    await page.click('[data-rftest=cwmsg1]');
    await onAir();
    st = await state();
    ok(st.test === 'cwmsg1' && st.rfPass >= 3, T + 'Transmit message 1 (worked out as about ' + st.rfPass + ' s)');
    await waitOff();
    const took = Date.now() - t0;
    await wait(() => document.getElementById('rfMsg').textContent.includes('Last RF test: finished'));
    ok(took >= st.rfPass * 1000 - 1500 && took < st.rfPass * 1000 + 2500 && (await state()).rfEnd === 'finished', T + `it ends by itself when the message is through (${took} ms): "finished"`);
    ok((await text('#rfDid')).includes('It was sent to its end, once.') && (await page.locator('#rfDid.hint').count()) === 1, T + 'and the page says it was sent to its end');
    await sleep(2300);

    // ---------------- a payload test
    const cfgA = await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()));
    const pre0 = await page.evaluate(() => Promise.all(['p01', 'p02'].map(id => fetch('/api/presets/' + id).then(r => r.text()))).then(a => a.join('\n')));
    await page.selectOption('#rfPay', 'saved:p01');
    await wait(() => !document.getElementById('rfPayFull').disabled);
    const before = rfPosts().length;
    await page.dblclick('#rfPayFull');
    await onAir();
    st = await state();
    ok(rfPosts().length === before + 1 && /^\/api\/test kind=payload&full=1&rf=1&ack=antenna-v1&seq=\d+&src=saved%3Ap01$/.test(rfPosts()[before]),
      T + 'Play full payload once: one request (also for a double click), naming the chosen payload and no time');
    ok(st.rfOn === true && st.test === 'payload' && (await text('#rfStatus')).startsWith('TRANSMITTING: full payload, one pass, about '), T + 'the payload test runs');
    await page.click('#rfStop');
    await waitOff();
    const cfg1 = await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()));
    const pre1 = await page.evaluate(() => Promise.all(['p01', 'p02'].map(id => fetch('/api/presets/' + id).then(r => r.text()))).then(a => a.join('\n')));
    ok(pre1 === pre0 && cfg1 === cfgA && cfgA.length > 100, T + 'testing a payload changed neither the saved payloads nor the fox\'s configuration');
    await sleep(2300);
    await page.selectOption('#rfPay', 'active');
    await page.click('#rfPayFull');
    await onAir();
    ok((await state()).test === 'payload' && /src=active$/.test(rfPosts()[rfPosts().length - 1]), T + 'the running payload as a test');

    // ---------------- reload while a test runs: no replay, no keeping alive; it ends
    posts = [];
    await page.reload();
    await wait(() => document.getElementById('band').textContent !== '');
    ok(!(await modalOpen()), T + 'reload in the same session: the antenna message is not shown again');
    await page.click('[data-tab=test]');
    st = await state();
    ok(st.rfOn === true, T + 'right after the reload the test still runs');
    await wait(() => document.getElementById('rfMsg').textContent.includes('nothing keeps it alive'));
    ok((await enabledRf()) === 0 && !(await page.isDisabled('#rfStop')), T + 'the reloaded page says so, offers STOP and no Transmit');
    await waitOff();
    st = await state();
    ok(st.rfEnd.includes('no longer reported in') && st.rfOn === false, T + 'it ends by itself within seconds of the reload');
    ok(rfPosts().length === 0 && keeps() === 0 && timePosts().length === 0, T + 'the reloaded page sent no RF request, did not report in, and did not touch the clock (it is right)');
    await wait(() => document.querySelectorAll('#rfPay option').length > 0 && document.getElementById('fmFreq').value !== '');
    await sleep(2300);
    ok((await enabledRf()) === nRf(o), T + 'after the test the reloaded page has the settings and choices it was refused meanwhile');

    // ---------------- the radio chip did not confirm "off": no RF test offered
    await page.route('**/api/state', async route => {
      // (fetched by the test itself, for which the fox's address leads nowhere)
      const resp = await route.fetch({ url: route.request().url().replace('10.73.80.1', '127.0.0.1') });
      const j = await resp.json();
      j.rfOff = false;
      await route.fulfill({ response: resp, body: JSON.stringify(j) });
    });
    await wait(() => !document.getElementById('rfFault').hidden);
    ok((await enabledRf()) === 0 && (await text('#rfFault')).includes('remove power'), T + 'chip fault reported: warning shown, no Transmit');
    await page.unroute('**/api/state');
    await wait(() => document.getElementById('rfFault').hidden);

    // ---------------- a page that is closed
    await wait(() => document.querySelectorAll('[data-rftest]:not([disabled])').length >= 5);
    await page.click('[data-rftest=cwmsg3]');
    await onAir();
    await page.close();
    page = await ctx.newPage();
    hook(page);
    await sleep(6200);
    await page.goto(url);
    await loaded();
    st = await state();
    ok(st.rfOn === false && st.rfEnd.includes('no longer reported in'), T + 'page closed during a test: off within the keep-alive time');
    ok(await modalOpen(), T + 'a new tab (its own session storage): the message is shown again');

    // ---------------- no token, forged token
    const noTok = (await direct('kind=id&full=1&rf=1&ack=antenna-v1&seq=' + st.rfSeq, ''))[0];
    const badTok = (await direct('kind=id&full=1&rf=1&ack=antenna-v1&seq=' + st.rfSeq, 'forged'))[0];
    ok(noTok === 403 && badTok === 403 && (await state()).rfOn === false, T + 'without the session token: refused');

    // ---------------- a new browser session: the message again
    await session();
    await page.goto(url);
    await wait(() => !document.getElementById('antModal').hidden);
    ok(await modalOpen(), T + 'a new browser session shows the antenna message again');
    await sleep(2300);
    ok(timePosts().length === 0 && testPosts().length === 0, T + 'the clock is right: nothing is sent for it; and no test');

    // ---------------- no session storage: the message every time, never an armed state
    await session(() => { Object.defineProperty(window, 'sessionStorage', { get() { throw new Error('denied'); } }); });
    await page.goto(url);
    await wait(() => !document.getElementById('antModal').hidden);
    await page.click('#antOk');
    await page.click('[data-tab=test]');
    await wait(() => document.querySelectorAll('[data-rftest]:not([disabled])').length >= 5);
    ok(true, T + 'without session storage: the message is shown, and reading it enables the buttons for this page');
    await page.reload();
    await wait(() => !document.getElementById('antModal').hidden);
    await page.evaluate(() => document.getElementById('p-test').hidden = false);
    ok((await modalOpen()) && (await enabledRf()) === 0 && testPosts().length === 0, T + '... and it is shown again after a reload, with Transmit off until it is read');
  };

  // Shorter: the panel and one CW and one payload test.
  const brief = async (url, o) => {
    const T = o.tag + ': ';
    const idle = o.manual ? 'manual' : 'usb';
    await session();
    await page.goto(url);
    await wait(() => !document.getElementById('antModal').hidden);
    let st = await state();
    ok(st.band === (o.is80 ? '80m' : '2m') && st.name === (o.is80 ? 'smartfox-80m.local' : 'smartfox-2m.local') && st.rfCap === true && st.rf === idle && st.rfOn === false,
      T + 'the fox names itself by its band: RF off, state "' + idle + '"');
    await sleep(2300);
    ok(testPosts().length === 0 && timePosts().length === 1 && (await state()).rfOn === false, T + 'message open: clock set once, no test');
    await page.click('#antOk');
    await page.click('[data-tab=test]');
    await wait(() => document.querySelectorAll('#rfPay option').length > 0);
    ok((await enabledRf()) === nRf(o) && (await text('#rfFreq')) === (o.is80 ? '3.5800' : '145.4500') && (await page.locator('[data-test]').count()) === 0, T + 'the RF test panel, five Transmit buttons');
    const opts = await page.locator('#rfPay option').allTextContents();
    ok(o.is80 ? opts.join('|') === 'The payload this fox runs|Starter: message and callsign|CW loop|With a file|With a tune' : opts.length === 6, T + 'payload choices for this band');
    await page.click('[data-rftest=cwmsg1]');
    await onAir();
    st = await state();
    ok(st.rfOn === true && st.test === 'cwmsg1', T + 'a keyed CW message as RF test');
    await page.click('#rfStop');
    await waitOff();
    ok((await state()).rfEnd === 'stopped', T + 'STOP');
    await sleep(2300);
    await page.selectOption('#rfPay', 'saved:p01');
    await page.click('#rfPayFull');
    await onAir();
    st = await state();
    ok(st.rfOn === true && st.test === 'payload', T + 'a saved payload as RF test');
    await page.click('#rfStop');
    await waitOff();
    if (o.is80) {
      // a frequency change is refused on 80 m as everywhere
      const s0 = await state();
      const [code, body] = await direct('kind=payload&src=saved%3Ap09&full=1&rf=1&ack=antenna-v1&seq=' + s0.rfSeq, s0.token);
      ok(code === 404 && body.includes('no such saved payload') && (await state()).rfOn === false, T + 'a payload that does not exist: refused');
    }
    if (shots) await page.screenshot({ path: shots + '/test-panel-' + o.tag.replace(/[ ,]+/g, '-') + '.png', fullPage: true });
  };

  // ================= the whole panel: regular firmware and manual-RF bench firmware, 2 m, at the fox's address
  await suite(`http://10.73.80.1:${pb}/`, { manual: false, is80: false, tag: '2 m regular' });
  await suite(`http://10.73.80.1:${pa}/`, { manual: true, is80: false, tag: '2 m bench' });
  // ================= 80 m, both
  await brief(`http://10.73.80.1:${pe}/`, { manual: false, is80: true, tag: '80 m regular' });
  await brief(`http://10.73.80.1:${pc}/`, { manual: true, is80: true, tag: '80 m bench' });

  // ================= the clock: off, unusable, refused
  await session();
  await page.goto(`http://127.0.0.1:${pb}/`);
  await wait(() => !document.getElementById('antModal').hidden);
  await page.click('#antOk');
  let st = await state();
  // the fox's clock an hour off
  await page.evaluate(t => fetch('/api/time', { method: 'POST', headers: { 'X-Fox-Token': t }, body: 'epoch=' + (Math.floor(Date.now() / 1000) - 3600) }), st.token);
  posts = [];
  await page.reload();
  await wait(() => document.getElementById('clockMsg').textContent !== '');
  st = await state();
  ok(timePosts().length === 1 && Math.abs(st.epoch - Date.now() / 1000) <= 3 && (await text('#clockMsg')) === 'The fox\'s clock was off: set from this computer when the page opened.',
    'clock an hour off: set once when the page opens, and said so');
  await sleep(4500);
  ok(timePosts().length === 1 && testPosts().length === 0 && (await state()).rfOn === false, '... once: not with every status, and nothing else was started');
  // off, with an RF test running when the page opens: not during the test, afterwards
  await page.evaluate(t => fetch('/api/time', { method: 'POST', headers: { 'X-Fox-Token': t }, body: 'epoch=' + (Math.floor(Date.now() / 1000) - 3600) }), st.token);
  await page.click('[data-tab=test]');
  await sleep(2300);
  await page.click('[data-rftest=id]');
  await onAir();
  posts = [];
  await page.reload();
  await wait(() => document.getElementById('band').textContent !== '');
  await sleep(2500);
  st = await state();
  ok(st.rfOn === true && timePosts().length === 0 && Math.abs(st.epoch - Date.now() / 1000) > 3000, 'clock off and an RF test running: the page does not touch the clock');
  await waitOff(); // nothing keeps the test alive
  await wait(() => document.getElementById('clockMsg').textContent !== '');
  st = await state();
  ok(timePosts().length === 1 && Math.abs(st.epoch - Date.now() / 1000) <= 3 && st.rfOn === false && testPosts().length === 0, '... and sets it once the test is over; that starts nothing');
  // the fox refuses: three tries, then the page says so and stops
  await page.evaluate(t => fetch('/api/time', { method: 'POST', headers: { 'X-Fox-Token': t }, body: 'epoch=' + (Math.floor(Date.now() / 1000) - 3600) }), st.token);
  await page.route('**/api/time', route => route.fulfill({ status: 409, contentType: 'application/json', body: '{"ok":false,"error":"simulated refusal"}' }));
  posts = [];
  await page.reload();
  await wait(() => document.getElementById('clockMsg').textContent.includes('could not be set automatically'));
  await sleep(4500);
  ok(timePosts().length === 3 && (await text('#clockMsg')) === 'The clock could not be set automatically (simulated refusal). Use the button.' &&
    (await page.locator('#clockMsg.error').count()) === 1, 'the fox refuses: three tries, then the page says so and stops trying');
  await page.unroute('**/api/time');
  // a slow answer: one request in flight, not one per status
  let release = null;
  await page.route('**/api/time', async route => { await new Promise(r => { release = r; }); await route.continue(); });
  posts = [];
  await page.reload();
  await wait(() => document.getElementById('band').textContent !== '');
  await sleep(6500);
  ok(timePosts().length === 1, 'a slow answer: one request in flight, however many statuses arrive meanwhile');
  release();
  await wait(() => document.getElementById('clockMsg').textContent.includes('set from this computer'));
  await page.unroute('**/api/time');
  // the button still works, and says what happened
  await page.click('#setClock');
  await wait(() => document.getElementById('clockMsg').textContent === 'Set from this computer.');
  ok(/^\/api\/time epoch=\d{10}$/.test(timePosts()[timePosts().length - 1]), 'the button on the Status page still sets the clock');
  // a computer whose clock is unusable: nothing is sent
  await page.evaluate(t => fetch('/api/time', { method: 'POST', headers: { 'X-Fox-Token': t }, body: 'epoch=' + (Math.floor(Date.now() / 1000) - 3600) }), st.token);
  await session(() => { Date.now = () => 86400000; });
  await page.goto(`http://127.0.0.1:${pb}/`);
  await wait(() => document.getElementById('clockMsg').textContent !== '');
  await sleep(2500);
  ok(timePosts().length === 0 && (await text('#clockMsg')).includes('This computer\'s clock looks wrong'), 'a computer with an unusable clock: nothing is sent, and the page says why');
  await page.click('#antOk');
  await page.click('#setClock');
  await sleep(500);
  ok(timePosts().length === 0 && (await text('#clockMsg')).includes('nothing was sent'), '... the button refuses as well');

  // ================= the address, and what the names are good for (2.0.0-rc.20)
  await session();
  const hops = [];
  page.on('response', r => { if (r.request().isNavigationRequest()) hops.push(r.status() + ' ' + r.url()); });
  await page.goto(`http://smartfox-2m.local:${pa}/api/state`);
  await loaded();
  ok(hops.join(', ') === `302 http://smartfox-2m.local:${pa}/api/state, 200 http://10.73.80.1/` && page.url() === 'http://10.73.80.1/',
    'the band\'s name leads to http://10.73.80.1/, whatever is asked for under it');
  await page.click('#antOk');
  st = await state();
  ok(st.name === 'smartfox-2m.local' && st.band === '2m', 'the page loads there, and the fox names itself smartfox-2m.local');
  await page.click('[data-tab=setup]');
  await page.fill('#cwWPM', '19');
  await wait(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
  await page.click('#save');
  await wait(() => document.getElementById('savebar').hidden);
  ok((await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()))).includes('cwWPM: 19'), 'Save from the page at the address reaches the fox (read back)');
  await page.fill('#cwWPM', '5'); // (as this simulator was started: a test long enough to look at)
  await wait(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
  await page.click('#save');
  await wait(() => document.getElementById('savebar').hidden);
  await page.click('[data-tab=test]');
  await sleep(2300);
  await page.click('[data-rftest=id]');
  await onAir();
  st = await state();
  ok(st.rfOn === true && st.test === 'id', 'an RF test from the page at the address runs');
  await waitOff();
  ok((await state()).rfEnd === 'finished', '... to its end');

  // Another machine on the network answers for a ".local" name: with a page of its own,
  // and then with the fox's address. To the browser that page and the fox are one site
  // now. It may even know the token: it must not get it here, nor start a test with it.
  // (Up to 2.0.0-rc.19 it did both under smartfox.local and under the band's name.)
  st = await state();
  for (const [name, own] of [['smartfox.local', false], ['smartfox-2m.local', true], ['smartfox-80m.local', false], ['evil.local', false]]) {
    const strange = await ctx.newPage();
    await strange.goto(`http://${name}/strange`);
    ok((await strange.title()) === 'not the fox' && (await strange.evaluate(() => location.origin)) === 'http://' + name, name + ': a page of another machine');
    const got = await strange.evaluate(async ([token, body]) => {
      const ask = (path, o) => fetch(path, o).then(r => r.text().then(t => (r.type === 'basic' ? r.status : r.type) + ' ' + t), () => 'nothing');
      const post = { method: 'POST', headers: { 'X-Fox-Token': token }, body };
      return [await ask('/'), await ask('/api/state'), await ask('/api/config'), await ask('/api/state', { redirect: 'manual' }), await ask('/api/state', { mode: 'no-cors' }),
        await ask('/api/test', post), await ask('/api/test', Object.assign({ redirect: 'manual' }, post)), await ask('/api/test', { method: 'POST', mode: 'no-cors', body })];
    }, [st.token, 'kind=id&full=1&rf=1&ack=antenna-v1&seq=' + st.rfSeq]);
    const refused = '403 {"ok":false,"error":"this fox answers to its own address only"}';
    ok(own ? got.join('|') === 'nothing|nothing|nothing|opaqueredirect |nothing|nothing|opaqueredirect |nothing' : got.every(g => g === refused), name + ': it reads nothing of the fox: ' + [...new Set(got)].join(' | '));
    ok(!got.join().includes(st.token), name + ': no session token');
    ok((await strange.evaluate(() => fetch('http://10.73.80.1/api/state').then(() => 'read', () => 'blocked'))) === 'blocked', name + ': it cannot read the fox at its address either');
    const after = await state();
    ok(after.rfOn === false && after.test === '' && after.rfSeq === st.rfSeq, name + ': no RF test, not even with the right token');
    const top = await strange.goto(`http://${name}/`);
    ok(own ? strange.url() === 'http://10.73.80.1/' && top.status() === 200 : top.status() === 403 && (await top.text()) === refused.slice(4),
      name + (own ? ': opened, it leads to the address' : ': opened, it is refused'));
    await strange.close();
  }
  // the other band, asked directly
  const asked = (port, host) => new Promise((yes, no) => http.get({ host: '127.0.0.1', port, path: '/api/state', headers: { Host: host } }, r => {
    let t = ''; r.on('data', d => { t += d; }); r.on('end', () => yes(r.statusCode + ' ' + (r.headers.location || '') + ' ' + (t.includes('"token"') ? 'token' : t.length ? 'text' : 'empty')));
  }).on('error', no));
  ok((await asked(pc, 'smartfox-80m.local')) === '302 http://10.73.80.1/ empty' && (await asked(pc, '10.73.80.1')) === '200  token', 'an 80 m fox: smartfox-80m.local leads to the address');
  ok((await asked(pc, 'smartfox-2m.local')) === '403  text' && (await asked(pc, 'smartfox.local')) === '403  text', 'an 80 m fox refuses smartfox-2m.local and smartfox.local');

  // ================= hard-inhibit bench firmware: it cannot transmit, and says so
  await session();
  await page.goto(`http://127.0.0.1:${pd}/`);
  await loaded();
  await sleep(2300);
  st = await state();
  ok(st.rfCap === false && st.rf === 'inhibit' && st.rfOn === false && !('rfSeq' in st), 'hard-inhibit firmware: no RF tests');
  ok(!(await modalOpen()), 'it shows no antenna message: there is nothing to transmit');
  await page.click('[data-tab=test]');
  ok((await page.isHidden('#rfBox')) && (await page.isVisible('#rfNo')) && (await text('#rfNo')).includes('cannot transmit') && (await text('#rfNo')).includes('install the regular SmartFOX firmware'),
    'the Test page explains that this firmware cannot transmit');
  ok((await page.locator('[data-rftest]:visible, #rfStop:visible, [data-test]').count()) === 0 && !(await page.evaluate(() => document.getElementById('p-test').innerText)).includes('without RF'),
    'no Transmit button, no old panel');
  ok(timePosts().length === 1 && testPosts().length === 0, 'its clock is set like any other; no test was asked for by the page');
  for (const body of ['kind=id&full=1&rf=1&ack=antenna-v1&seq=1', 'kind=payload&src=active&full=1&rf=1&ack=antenna-v1&seq=1']) {
    const [code] = await direct(body, st.token);
    const s1 = await state();
    ok(code === 403 && s1.rfOn === false && s1.test === '', 'hard-inhibit firmware: "' + body.split('&full')[0] + '" with RF is refused');
  }
  if (shots) await page.screenshot({ path: shots + '/test-inhibit.png', fullPage: true });

  // ================= messages 2 and 3: a suggestion for an empty field, nothing by itself
  await page.click('[data-tab=setup]');
  ok((await page.inputValue('#cwMessage2')) === 'VVV VVV TEST' && (await page.inputValue('#cwMessage3')) === 'MOE MOI MOS MOH MO5' &&
    (await page.locator('[data-suggest]:visible').count()) === 0, 'a new fox has the two test messages; a message with a text gets no suggestion');
  await page.fill('#cwMessage2', '');
  await page.fill('#cwMessage3', 'MY OWN');
  await wait(() => !document.getElementById('save').disabled && !document.getElementById('savebar').hidden);
  await page.click('#save');
  await wait(() => document.getElementById('savebar').hidden);
  await page.reload();
  await loaded();
  await page.click('[data-tab=setup]');
  let saved = await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()));
  ok((await page.inputValue('#cwMessage2')) === '' && saved.includes('cwMessage2: ""') && saved.includes('cwMessage3: "MY OWN"'), 'a message emptied on purpose stays empty, a changed one stays changed (saved, reloaded)');
  ok((await page.isVisible('[data-suggest=cwMessage2]')) && (await page.isHidden('[data-suggest=cwMessage3]')), 'the empty one gets a button that offers the text; the other none');
  posts = [];
  await page.click('[data-suggest=cwMessage2]');
  ok((await page.inputValue('#cwMessage2')) === 'VVV VVV TEST' && !(await page.evaluate(() => document.getElementById('savebar').hidden)) && posts.filter(p => !p.startsWith('/api/config/validate')).length === 0,
    'pressing it fills the field and saves nothing: Save is still to be pressed');
  saved = await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()));
  ok(saved.includes('cwMessage2: ""'), 'the fox still has the empty message');

  ok(errs.length === 0, 'no script errors in the page: ' + errs.join(' | '));
  await browser.close();
  other.close();
  console.log(n + ' Test-page browser checks passed');
})().catch(e => { console.error('FAIL ' + e.message); process.exit(1); });
