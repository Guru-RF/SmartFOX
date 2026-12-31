// Browser smoke test of the real web page against foxsim (test/host/run.sh sim).
// Needs playwright-core and a Chromium:
//   NODE_PATH=<dir with playwright-core> CHROME=/usr/bin/chromium \
//     NOSENSORS_PORT=<port> node test/host/browser_smoke.js <2m port> <80m port> [screenshot dir]
// NOSENSORS_PORT: a third simulator started with "nosensors".
// Both simulators must be running. Synthetic data only.
const { chromium } = require('playwright-core');
const assert = require('assert'), fs = require('fs'), os = require('os'), path = require('path');

(async () => {
  const p2 = process.argv[2] || '8073', p80 = process.argv[3] || '8074', shots = process.argv[4];
  const browser = await chromium.launch({ executablePath: process.env.CHROME || '/usr/bin/chromium', headless: true });
  const page = await browser.newPage({ viewport: { width: 1100, height: 900 } });
  const errs = [], sentTests = [];
  let expectRefusals = false;
  // The antenna message is tested in browser_rf.js; here it is taken as read.
  await page.addInitScript(() => { try { sessionStorage.setItem('smartfox.antenna.v1.SIM0000000000000', '1'); } catch (e) { /* none */ } });
  page.on('request', r => { if (r.method() === 'POST' && new URL(r.url()).pathname === '/api/test') sentTests.push(r.postData()); });
  page.on('console', m => { if (m.type() === 'error' && !expectRefusals) errs.push(m.text()); });
  page.on('pageerror', e => errs.push('pageerror ' + e.message));
  const text = id => page.textContent(id);
  const wait = (fn, arg) => page.waitForFunction(fn, arg, { timeout: 8000 });
  let n = 0;
  const ok = (cond, what) => { n++; assert.ok(cond, what); console.log('ok   ' + what); };

  // ---- 2 m
  await page.goto(`http://127.0.0.1:${p2}/`);
  await wait(() => document.getElementById('band').textContent !== '');
  ok((await text('#band')) === '2 m FM', 'band shown: 2 m FM');
  ok((await text('#rf')) === 'RF off', 'header says RF off');
  ok((await text('#sRfWhy')).includes('computer is connected'), 'status explains why RF is off');

  await page.click('[data-tab=setup]');
  await wait(() => document.getElementById('fmFreq').value !== '');
  ok(!(await page.isChecked('#txEnable')), 'transmitting is off in a new configuration');
  await page.fill('#fmFreq', '3.580');
  await wait(() => document.querySelector('[data-issue=fmFreq]').textContent !== '');
  ok((await page.isDisabled('#save')), 'an 80 m frequency on a 2 m fox blocks Save');
  await page.fill('#fmFreq', '144.800');
  await page.fill('#idCallsign', 'on0tst');
  await page.check('#txEnable');
  await wait(() => !document.getElementById('save').disabled);

  await page.click('[data-tab=payload]');
  await page.click('#modeAdv');
  await page.fill('#payload', 'signal\ncwmsg1\nplay nokia.rtttl\nplay gone.wav\nbogus\nwait 10\n');
  await wait(() => document.getElementById('payloadIssues').textContent.includes('bogus'));
  const pi = await text('#payloadIssues');
  ok(pi.includes('Step 5') && pi.includes('gone.wav'), 'payload: unknown command and missing file reported per line');
  ok((await page.locator('#plan li').count()) === 6, 'payload preview lists the steps');
  await page.fill('#payload', 'signal\ncwmsg1\nplay nokia.rtttl\nid\nwait 10\n');
  await wait(() => !document.getElementById('save').disabled);
  await page.click('#save');
  await wait(() => document.getElementById('savebar').hidden);
  await wait(() => document.getElementById('banner').textContent.includes('restart'));
  ok(true, 'saved; page says a restart is needed');
  if (shots) await page.screenshot({ path: shots + '/ui-2m-payload.png' });

  await page.click('[data-tab=files]');
  await wait(() => document.querySelectorAll('#files tbody tr').length > 0);
  let files = await page.locator('#files tbody tr td:first-child').allTextContents();
  ok(files.includes('nokia.rtttl') && !files.includes('config.txt') && !files.includes('notes.txt'), 'file list shows audio files only');
  await page.setInputFiles('#upload', { name: 'beep.rtttl', mimeType: 'text/plain', buffer: Buffer.from('Beep:d=4,o=5,b=120:c,e,g') });
  await wait(() => document.getElementById('upMsg').textContent.includes('is on the fox'));
  expectRefusals = true;
  await page.setInputFiles('#upload', { name: 'fake.wav', mimeType: 'audio/wav', buffer: Buffer.alloc(3000, 65) });
  await wait(() => document.getElementById('upMsg').textContent.includes('Not stored'));
  await page.setInputFiles('#upload', { name: 'config.txt', mimeType: 'text/plain', buffer: Buffer.from('x') });
  await wait(() => document.getElementById('upMsg').textContent.includes('Not stored'));
  expectRefusals = false;
  await wait(() => document.querySelectorAll('#files tbody tr').length === 2);
  files = await page.locator('#files tbody tr td:first-child').allTextContents();
  ok(files.includes('beep.rtttl') && !files.includes('fake.wav'), 'upload: a ringtone is stored, a fake WAV and config.txt are refused');
  const del = page.locator('#files tbody tr', { hasText: 'beep.rtttl' }).locator('button.del'); // (the row also has Play, since rc.16)
  await del.click();
  ok((await del.textContent()) === 'Really delete?', 'delete asks first');
  await del.click();
  await wait(() => document.querySelectorAll('#files tbody tr').length === 1);
  ok(true, 'deleted after confirming');

  // The Test page is the RF test panel and nothing else: no tests without RF.
  await page.click('[data-tab=test]');
  ok(await page.isVisible('#rfBox') && (await page.locator('[data-test]').count()) === 0 && (await page.locator('#testStop, #testSec, #tryRun').count()) === 0,
    'Test page: the RF test panel; the tests without RF are gone');
  ok(!(await page.evaluate(() => document.getElementById('p-test').innerText)).includes('without RF'), 'nothing on it offers a test without RF');
  ok((await text('#rfStatus')) === 'TX off' && (await page.isDisabled('#rfStop')) && (await text('#rf')) === 'RF off', 'TX status and STOP are shown; RF is off');
  ok(sentTests.length === 0, 'looking at the page asked for no test');

  await page.click('[data-tab=system]');
  const cfg = await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()));
  ok(cfg.includes('idCallsign: "ON0TST"') && cfg.includes('txEnable: true') && cfg.includes('fmFreq: "144.800"'), 'export holds what was saved');
  await page.setInputFiles('#import', { name: 'config.txt', mimeType: 'text/plain',
    buffer: Buffer.from('fmFreq: "145.450"\ncwWPM: 20\nidCallsign: "ON0OLD"\ncwMessage1: "MOE"\npayload: |\n  signal\n  cwmsg1\n  id\n  wait 20\n') });
  await wait(() => document.getElementById('importMsg').textContent.startsWith('config.txt loaded'));
  ok((await page.inputValue('#cwWPM')) === '20' && !(await page.evaluate(() => document.getElementById('savebar').hidden)),
    'import of a 1.x config.txt fills the form and waits for Save');
  const still = await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()));
  ok(still === cfg, 'import alone changes nothing on the fox');
  await page.click('#revert');
  await wait(() => document.getElementById('savebar').hidden);
  // The same file again after it was not loaded (2.0.0-rc.20). Given to the field as
  // the browser's own file dialog does it: that makes no event when it is in there already.
  {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'smartfox-import-')), file = path.join(dir, 'config.txt');
    const good = 'fmFreq: "145.500"\ncwWPM: 18\nidCallsign: "ON0TST"\npayload: |\n  id\n  wait 5\n';
    const cdp = await page.context().newCDPSession(page), { root } = await cdp.send('DOM.getDocument');
    const { nodeId } = await cdp.send('DOM.querySelector', { nodeId: root.nodeId, selector: '#import' });
    const choose = text => { fs.writeFileSync(file, text); return cdp.send('DOM.setFileInputFiles', { nodeId, files: [file] }); };
    const said = what => wait(t => document.getElementById('importMsg').textContent === t, what);
    const field = () => page.evaluate(() => { const f = document.getElementById('import'); return f.value + f.files.length; });
    const loaded = 'config.txt loaded. Check Setup and Payload, then save.';
    try {
      await choose(good + '#'.repeat(9000));
      await said('config.txt is too large to be a config.txt.');
      ok((await field()) === '0', 'a config.txt that is too large: refused, and the field is empty');
      await choose(good);
      await said(loaded);
      ok((await page.inputValue('#cwWPM')) === '18' && (await field()) === '0', 'the same file, made smaller and chosen again, is loaded');
      await page.click('#revert');
      await wait(() => document.getElementById('savebar').hidden && document.getElementById('cwWPM').value !== '18');
      expectRefusals = true;
      await page.route('**/api/config/validate', r => r.abort());
      await choose(good);
      await said('Not loaded: the fox did not answer. Choose the file again.');
      ok((await page.inputValue('#cwWPM')) !== '18' && (await page.locator('#importMsg.error').count()) === 1 && (await field()) === '0', 'the fox does not answer: said, and the field is empty');
      await page.unroute('**/api/config/validate');
      expectRefusals = false;
      await choose(good);
      await said(loaded);
      ok((await page.inputValue('#cwWPM')) === '18' && (await page.locator('#importMsg.error').count()) === 0, 'the same file, chosen again when the fox answers, is loaded');
      await page.click('#revert');
      await wait(() => document.getElementById('savebar').hidden);
      ok((await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()))) === cfg, 'none of that changed anything on the fox');
    } finally { fs.rmSync(dir, { recursive: true }); }
  }
  // The sentence under "Slot" in Setup is about the slot that was loaded (2.0.0-rc.20).
  for (const [slot, sentence] of [[3, 'This fox transmits during minute 3 of every 5 minutes.'], [0, 'No slot: the payload repeats all the time.']]) {
    await page.setInputFiles('#import', { name: 'config.txt', mimeType: 'text/plain', buffer: Buffer.from(cfg.replace(/ardfSlot: .*/, 'ardfSlot: ' + slot)) });
    await wait(s => document.getElementById('ardfSlot').value === String(s), slot);
    ok((await text('#slotHint')) === sentence, 'a config.txt with slot ' + slot + ' is loaded: "' + sentence + '"');
  }
  await page.click('#revert');
  await wait(() => document.getElementById('savebar').hidden);
  await page.click('#restart');
  ok((await text('#restart')) === 'Click again to confirm', 'restart asks first');
  await page.click('#restart');
  await wait(() => document.getElementById('banner').textContent.includes('restarts'));
  await wait(() => document.getElementById('sCall').textContent === 'ON0TST');
  ok(true, 'after the restart the fox runs the saved callsign');
  await page.click('[data-tab=setup]');
  if (shots) await page.screenshot({ path: shots + '/ui-2m-setup.png', fullPage: true });

  // ---- 80 m
  await page.goto(`http://127.0.0.1:${p80}/`);
  await wait(() => document.getElementById('band').textContent !== '');
  ok((await text('#band')) === '80 m CW', 'band shown: 80 m CW');
  ok(await page.evaluate(() => document.getElementById('tabFiles').hidden), '80 m: no audio files page');
  await page.click('[data-tab=setup]');
  ok(await page.evaluate(() => document.querySelector('.only2m').hidden), '80 m: no tone and volume fields');
  await wait(() => document.getElementById('fmFreq').value !== '');
  await page.fill('#fmFreq', '145.450');
  await wait(() => document.querySelector('[data-issue=fmFreq]').textContent !== '');
  ok(await page.isDisabled('#save'), 'a 2 m frequency on an 80 m fox blocks Save');
  await page.click('#revert');
  await page.click('[data-tab=status]');
  if (shots) await page.screenshot({ path: shots + '/ui-80m-status.png' });
  await page.setViewportSize({ width: 390, height: 800 });
  const overflow = await page.evaluate(() => document.documentElement.scrollWidth > window.innerWidth);
  ok(!overflow, 'phone width: no sideways scrolling');
  if (shots) await page.screenshot({ path: shots + '/ui-80m-phone.png' });

  // ---- the session: valid status gives the page its token, and a normal
  // Save of a setting that has nothing to do with RF reaches the fox
  {
    const sent = [];
    const onReq = r => { if (r.method() !== 'GET') sent.push({ url: r.url(), token: r.headers()['x-fox-token'] }); };
    page.on('request', onReq);
    await page.setViewportSize({ width: 1100, height: 900 });
    await page.goto(`http://127.0.0.1:${p80}/`);
    await wait(() => document.getElementById('band').textContent !== '');
    const tok = (await (await page.context().request.get(`http://127.0.0.1:${p80}/api/state`)).json()).token;
    ok(typeof tok === 'string' && tok.length >= 16, 'status carries a session token');
    await page.click('[data-tab=setup]');
    await wait(() => document.getElementById('cwWPM').value !== '');
    const was = await page.inputValue('#cwWPM');
    const now = was === '19' ? '21' : '19';
    await page.fill('#cwWPM', now);
    await wait(() => !document.getElementById('savebar').hidden && !document.getElementById('save').disabled);
    await page.click('#save');
    await wait(() => document.getElementById('savebar').hidden);
    const back = await page.evaluate(() => fetch('/api/config.txt').then(r => r.text()));
    ok(back.includes('cwWPM: ' + now + '\n'), 'Save persists a non-RF setting (CW speed): read back from the fox');
    ok(sent.length >= 1 && sent.every(r => r.token === tok), 'every change carried the session token from the status');

    // The rc.2 fault: the fox answers /api/state with something that is not
    // JSON. No session; Save must explain, send nothing, and keep the edit.
    sent.length = 0;
    expectRefusals = true;
    await page.route('**/api/state', route => route.fulfill({ status: 200, contentType: 'application/json',
      body: '{"v":"x","token":"never-parsed","up":1,"bat":,"temp":,"epoch":-1}' }));
    await page.goto(`http://127.0.0.1:${p80}/`);
    await wait(() => document.getElementById('banner').textContent.includes('cannot be read'));
    ok((await text('#rf')) === 'status unreadable', 'unreadable status is named as such, not as "no connection"');
    await page.click('[data-tab=setup]');
    await wait(() => document.getElementById('fmFreq').value !== '');
    ok((await page.inputValue('#cwWPM')) === now, 'the settings are still shown (reading them needs no session)');
    await page.fill('#cwWPM', '17');
    await page.fill('#idCallsign', 'ON0KEEP');
    await wait(() => !document.getElementById('savebar').hidden);
    await wait(() => document.getElementById('saveMsg').textContent.includes('no session'));
    ok(await page.isDisabled('#save'), 'without a session Save is disabled and says why');
    await page.evaluate(() => { const b = document.getElementById('save'); b.disabled = false; b.click(); });
    await wait(() => document.getElementById('saveMsg').textContent.startsWith('Not saved.'));
    ok(sent.length === 0, 'nothing was sent without a token (no request with an empty token)');
    ok((await page.inputValue('#cwWPM')) === '17' && (await page.inputValue('#idCallsign')) === 'ON0KEEP', 'the edits are still in the form');
    const untouched = await (await page.context().request.get(`http://127.0.0.1:${p80}/api/config.txt`)).text();
    ok(untouched === back, 'the fox is unchanged');
    // The status becomes readable again: the same edits can be saved.
    await page.unroute('**/api/state');
    expectRefusals = false;
    await wait(() => document.getElementById('rf').textContent === 'RF off');
    await wait(() => !document.getElementById('save').disabled);
    ok((await page.inputValue('#cwWPM')) === '17', 'edits survive until the session is there');
    await page.click('#save');
    await wait(() => document.getElementById('savebar').hidden);
    const after = await (await page.context().request.get(`http://127.0.0.1:${p80}/api/config.txt`)).text();
    ok(after.includes('cwWPM: 17\n') && after.includes('idCallsign: "ON0KEEP"'), 'once the status loads, Save works and persists');
    ok(sent.length >= 1 && sent.every(r => r.token === tok), 'with the real token');
    // a forged or missing token is still refused by the fox
    const forged = await page.context().request.post(`http://127.0.0.1:${p80}/api/config`, { data: after, headers: { 'X-Fox-Token': 'never-parsed' } });
    const none = await page.context().request.post(`http://127.0.0.1:${p80}/api/config`, { data: after });
    ok(forged.status() === 403 && none.status() === 403, 'token validation on the fox is unchanged: wrong or no token is refused');
    page.off('request', onReq);
    await page.click('[data-tab=status]');
  }

  // ---- every reply the page gets is strict JSON; readings are numbers
  {
    const st = await page.evaluate(() => fetch('/api/state').then(r => r.text()));
    const parsed = JSON.parse(st);
    ok(typeof parsed.bat === 'number' && typeof parsed.temp === 'number' && typeof parsed.epoch === 'number', 'state is strict JSON with numeric bat, temp, epoch');
    const cfg = JSON.parse(await page.evaluate(() => fetch('/api/config').then(r => r.text())));
    ok(/^[0-9]+\.[0-9]+$/.test(cfg.cfg.batLowVolts) && /^[0-9]+\.[0-9]+$/.test(cfg.cfg.batCutoffVolts), 'config JSON carries the battery thresholds');
  }

  // ---- a fox without valid sensor readings (null): shown as missing, not as 0
  if (process.env.NOSENSORS_PORT) {
    const pn = process.env.NOSENSORS_PORT;
    await page.setViewportSize({ width: 1100, height: 900 });
    await page.goto(`http://127.0.0.1:${pn}/`);
    await wait(() => document.getElementById('band').textContent !== '');
    const raw = await page.evaluate(() => fetch('/api/state').then(r => r.text()));
    const j = JSON.parse(raw);
    ok(j.bat === null && j.temp === null && raw.includes('"bat":null,"temp":null'), 'no reading is sent as null');
    ok((await text('#sBat')) === '–' && (await text('#sTemp')) === '–', 'page shows a dash for a missing reading, not 0 or NaN');
    ok((await text('#sBatHint')) === 'No battery reading.', 'page says there is no battery reading');
    ok((await text('#rf')) === 'RF off' && (await text('#sFreq')) !== '–', 'the rest of the status still shows');
    await page.click('[data-tab=setup]');
    await wait(() => document.getElementById('fmFreq').value !== '');
    ok((await page.inputValue('#batLowVolts')) === '3.5' && (await page.inputValue('#batCutoffVolts')) === '3.0', 'battery thresholds arrive as text with digits');
    if (shots) { await page.click('[data-tab=status]'); await page.screenshot({ path: shots + '/ui-no-readings.png' }); }
    await page.goto(`http://127.0.0.1:${p80}/`);
    await wait(() => document.getElementById('band').textContent !== '');
  } else console.log('skip (NOSENSORS_PORT not set): null readings in the page');

  // ---- another origin (here: the other simulator) cannot read or change the fox
  expectRefusals = true;
  const before = await page.evaluate(() => fetch('/api/state').then(r => r.json()).then(j => j.up));
  const read = await page.evaluate(u => fetch(u).then(r => 'read ' + r.status).catch(() => 'blocked'), `http://127.0.0.1:${p2}/api/state`);
  ok(read === 'blocked', 'cross-origin read of /api/state is blocked');
  await page.evaluate(u => fetch(u, { method: 'POST', mode: 'no-cors', body: '' }).catch(() => 0), `http://127.0.0.1:${p2}/api/usbdisk`);
  const st = await (await page.context().request.get(`http://127.0.0.1:${p2}/api/state`)).json();
  ok(st.storage === 'fox', 'cross-origin POST changed nothing');
  expectRefusals = false;
  ok(before > 0 && errs.length === 0, 'no script errors on the page' + (errs.length ? ': ' + errs.join(' | ') : ''));
  await browser.close();
  console.log(n + ' browser checks passed');
})().catch(e => { console.error('FAIL ' + e.message); process.exit(1); });
