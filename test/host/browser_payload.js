// Browser test of the payload editor and the saved payloads (2.0.0-rc.4),
// on the real page against three fresh simulators:
//   foxsim 2m <A> fresh     a new 2 m fox (demo audio files there)
//   foxsim 2m <B>           a 2 m fox with an older drive (no demo files)
//   foxsim 80m <C> fresh    a new 80 m fox
//   NODE_PATH=<dir with playwright-core> node test/host/browser_payload.js <A> <B> <C> [screenshot dir]
// Synthetic data only. Nothing here can transmit: the simulator has no radio.
const { chromium } = require('playwright-core');
const assert = require('assert');

(async () => {
  const pa = process.argv[2], pb = process.argv[3], pc = process.argv[4], shots = process.argv[5];
  const browser = await chromium.launch({ executablePath: process.env.CHROME || '/usr/bin/chromium', headless: true });
  const page = await browser.newPage({ viewport: { width: 1100, height: 1000 } });
  const errs = [];
  // Refusals the test provokes on purpose (409, 422, 404, 403) are logged by
  // the browser as failed resources; anything else is a fault in the page.
  page.on('console', m => { if (m.type() === 'error' && !m.text().startsWith('Failed to load resource')) errs.push(m.text()); });
  page.on('pageerror', e => errs.push('pageerror ' + e.message));
  const sent = [];
  page.on('request', r => { if (r.method() !== 'GET') sent.push(r.method() + ' ' + new URL(r.url()).pathname); });
  const text = id => page.textContent(id);
  const wait = (fn, arg) => page.waitForFunction(fn, arg, { timeout: 8000 });
  const val = id => page.inputValue(id);
  let n = 0;
  const ok = (cond, what) => { n++; assert.ok(cond, what); console.log('ok   ' + what); };
  // The antenna message is tested in browser_rf.js; here it is taken as read.
  await page.addInitScript(() => { try { sessionStorage.setItem('smartfox.antenna.v1.SIM0000000000000', '1'); } catch (e) { /* none */ } });
  const get = path => page.evaluate(p => fetch(p, { cache: 'no-store' }).then(r => r.text()), path);
  const state = async () => JSON.parse(await get('/api/state'));
  const stepTexts = () => page.evaluate(() => document.getElementById('payload').value.split('\n').filter(l => l.trim()));
  const rows = () => page.locator('#steps > li').count();
  const quiet = () => wait(() => document.getElementById('saveMsg').textContent !== '' || document.getElementById('savebar').hidden);
  const open = async port => {
    await page.goto(`http://127.0.0.1:${port}/`);
    await wait(() => document.getElementById('band').textContent !== '' && document.getElementById('fmFreq').value !== '');
    await page.click('[data-tab=payload]');
    await wait(() => document.querySelectorAll('#presetSel option').length > 0);
  };
  const STARTER2 = ['signal', 'cwmsg1', 'wait 1', 'id', 'nosignal', 'wait 20'];

  // ================= a new 2 m fox
  await open(pa);
  ok((await val('#fmFreq')) === '145.450', 'new 2 m fox: default frequency 145.450 MHz');
  ok(!(await page.isChecked('#txEnable')), 'new 2 m fox: transmitting is off');
  ok(JSON.stringify(await stepTexts()) === JSON.stringify(STARTER2), 'new 2 m fox: short starter payload that needs no file');
  ok((await rows()) === 6 && (await text('#payloadIssues')) === '', 'starter shows as 6 steps without any remark');
  ok(!(await text('#planTotal')).includes('at least'), 'starter has a known length');
  ok((await page.isVisible('#stepsView')) && !(await page.isVisible('#payload')), 'the step editor is what opens; the text editor is behind "Advanced"');
  let opts = await page.locator('#presetSel option').allTextContents();
  ok(opts.length === 2 && opts[0].startsWith('Starter') && opts[1].startsWith('Audio demo'), 'samples: Starter and Audio demo');
  let st = await state();
  ok(st.rfOn === false && st.test === '' && st.txEnable === false, 'looking at the page starts nothing: RF off, no test');

  // ---- the audio demo: load it, nothing happens on the fox
  sent.length = 0;
  await page.selectOption('#presetSel', 'audio-demo');
  await page.click('#presetLoad');
  await wait(() => document.getElementById('payload').value.includes('play demo.mod'));
  await quiet();
  const demoLines = await stepTexts();
  ok(['play demo.rtttl', 'play demo.wav', 'play demo.mod'].every(l => demoLines.includes(l)), 'audio demo plays one RTTTL, one WAV and one MOD file by name');
  ok((await text('#presetMsg')).includes('Nothing has changed on the fox'), 'loading says nothing changed on the fox');
  ok(!sent.some(s => s.includes('/api/config') && !s.includes('validate')) && !sent.some(s => s.includes('/api/test')), 'loading a sample saves nothing and starts nothing');
  st = await state();
  ok(st.rfOn === false && st.test === '', 'after loading the audio demo: RF off, no test running');
  ok((await get('/api/config.txt')).includes('  wait 20\n') && !(await get('/api/config.txt')).includes('demo'), 'the fox still has its own payload');
  ok(await page.isHidden('#demoBox'), 'new fox: the three demo files are there, no missing-file notice');
  const playSel = await page.locator('#steps select[aria-label$="what it does"]').evaluateAll(els => els.filter(e => e.value === 'play').length);
  ok(playSel === 3, 'three "Play an audio file" steps');
  const chosen = await page.locator('#steps li [data-p="File"]').evaluateAll(els => els.map(e => e.selectedOptions[0].textContent));
  ok(JSON.stringify(chosen) === JSON.stringify(['demo.rtttl', 'demo.wav', 'demo.mod']), 'each file step shows a file that is really on the fox');
  ok((await text('#payloadIssues')).includes('notes') && !(await text('#steps')).includes('not on the fox'), 'no missing files; the only remark is about note lines');
  ok(!(await page.isDisabled('#save')), 'the audio demo could be saved to the fox');
  const fileOpts = await page.locator('#steps li [data-p="File"]').first().locator('option').allTextContents();
  ok(fileOpts.includes('demo.wav') && !fileOpts.includes('config.txt'), 'file choices come from the fox\'s audio files');
  if (shots) await page.screenshot({ path: shots + '/rc4-2m-audio-demo.png', fullPage: true });

  // ---- no "try without RF" any more: a payload is tested on the Test page
  ok((await page.locator('#tryRun, #tryStop').count()) === 0 && (await page.evaluate(() => document.getElementById('p-payload').innerText)).includes('choose it on the Test page'),
    'the editor has no try without RF; it points to the Test page');
  st = await state();
  ok(st.test === '' && st.rfOn === false && st.rf === 'usb', 'nothing runs, RF off');

  // ---- steps: add, edit, reorder with the keyboard, delete, a wrong value
  await page.selectOption('#presetSel', 'starter');
  await page.click('#presetLoad');
  await wait(() => document.getElementById('presetLoad').textContent.includes('Replace') || !document.getElementById('payload').value.includes('demo'));
  ok(JSON.stringify(await stepTexts()) === JSON.stringify(STARTER2), 'starter loaded again (the audio demo is a sample: no question asked)');
  await page.selectOption('#addKind', 'wait');
  await page.click('#addStep');
  ok((await rows()) === 7 && (await stepTexts())[6] === 'wait 5', 'Add: a Wait step at the end');
  ok(await page.evaluate(() => document.activeElement.closest('li') === document.querySelector('#steps > li:last-child')), 'keyboard focus is on the new step');
  await page.locator('#steps > li:last-child [data-p="Seconds"]').fill('7');
  ok((await stepTexts())[6] === 'wait 7', 'editing the seconds changes that line');
  await page.locator('#steps > li:last-child button[aria-label="Move step 7 up"]').focus();
  await page.keyboard.press('Enter');
  ok((await stepTexts())[5] === 'wait 7' && (await stepTexts())[6] === 'wait 20', 'Enter on "Move up" moves the step');
  ok(await page.evaluate(() => document.activeElement.getAttribute('aria-label') === 'Move step 6 up'), 'focus follows the moved step');
  await page.keyboard.press('Enter');
  await page.keyboard.press('Tab');
  await page.keyboard.press('Space');
  ok((await stepTexts())[5] === 'wait 7', 'up, then Tab to "Move down" and Space: back where it was');
  await page.locator('#steps > li:nth-child(6) [data-p="Seconds"]').fill('99999');
  await wait(() => document.querySelector('#steps > li:nth-child(6)').classList.contains('bad'));
  ok((await page.locator('#steps > li:nth-child(6) .iss').textContent()).includes('0 to 3600'), 'a wrong value is explained under its own step');
  ok(await page.isDisabled('#save'), 'and blocks Save');
  await page.locator('#steps > li:nth-child(6) button[aria-label="Delete step 6"]').click();
  await wait(() => !document.getElementById('savebar').offsetParent || !document.getElementById('save').disabled);
  ok(JSON.stringify(await stepTexts()) === JSON.stringify(STARTER2), 'Delete removes the step');
  const unnamed = await page.evaluate(() => Array.from(document.querySelectorAll('#steps select, #steps input, #steps button')).filter(e =>
    !(e.getAttribute('aria-label') || (e.closest('label') && e.closest('label').textContent.trim()))).length);
  const tags = await page.evaluate(() => Array.from(new Set(Array.from(document.querySelectorAll('#steps .line > *')).map(e => e.tagName))).sort().join());
  ok(unnamed === 0 && tags === 'B,DIV,LABEL', 'every step control is a native, labelled control (keyboard and screen reader)');

  // ---- Advanced: what is typed is kept, also what the step editor has no form for
  const ADV = '# my note\nsignal\nrepeat 2\n  cwmsg1\n  repeat 3\n    tone 800 200\n  end\n  homing 4\nend\nwait   5\ncw0\nid\nnosignal\n';
  await page.click('#modeAdv');
  await page.fill('#payload', ADV);
  await page.click('#modeSteps');
  ok((await rows()) === 13, 'nested repeats, a note and older commands: 13 rows');
  ok((await val('#payload')) === ADV, 'looking at them as steps changes nothing in the text');
  const raws = await page.locator('#steps li [data-p="Text"]').evaluateAll(els => els.map(e => e.value));
  ok(JSON.stringify(raws) === JSON.stringify(['homing 4', 'wait   5', 'cw0']), 'commands without a form are shown as text, as typed');
  ok((await page.locator('#steps li.note input[data-p="Note"]').inputValue()) === '# my note', 'the note is shown as a note');
  const indent = await page.locator('#steps > li').evaluateAll(els => els.map(e => parseInt(e.style.marginLeft, 10)));
  ok(indent[3] === 14 && indent[5] === 28 && indent[8] === 0, 'steps inside a repeat are indented');
  await page.locator('#steps li [data-p="Hz"]').fill('900');
  ok((await val('#payload')) === ADV.replace('    tone 800 200', '    tone 900 200'), 'editing one step changes that one line and keeps its indentation');
  await page.locator('#steps li [data-p="Hz"]').fill('800');
  await wait(() => document.getElementById('payloadIssues').textContent.includes('notes') && !document.getElementById('save').disabled);
  ok(!(await text('#payloadIssues')).includes('error') && (await page.locator('#steps li.bad').count()) === 0, 'the fox accepts it');

  // ---- save under a title: on the fox, not in the configuration
  const cfgBefore = await get('/api/config.txt');
  sent.length = 0;
  await page.click('#presetSave');
  await wait(() => document.getElementById('presetMsg').textContent !== '');
  ok((await text('#presetMsg')).includes('title first') && sent.length === 0, 'no title: asked for one, nothing sent');
  await page.fill('#presetTitle', 'Hunt A');
  await page.click('#presetSave');
  await wait(() => document.getElementById('presetMsg').textContent.includes('Saved on the fox'));
  ok((await page.locator('#presetSel optgroup[label="Saved on this fox"] option').allTextContents()).join() === 'Hunt A', 'it appears under "Saved on this fox"');
  ok((await get('/api/config.txt')) === cfgBefore, 'the fox\'s config.txt is unchanged by saving a payload under a title');
  ok(JSON.parse(await get('/api/presets/p01')).text === ADV, 'stored on the fox byte for byte: note, nesting, spacing, older commands');
  ok(!sent.some(s => s === 'POST /api/config' || s === 'POST /api/test'), 'no configuration save, no test');
  ok(await page.evaluate(() => Object.keys(localStorage).length === 0 &&
    Object.keys(sessionStorage).every(k => k.indexOf('smartfox.antenna.v1.') === 0 && sessionStorage.getItem(k) === '1')),
    'nothing is kept in the browser but the note that the antenna message was read (this session only)');

  // ---- same title again: asks before replacing
  await page.click('#modeAdv');
  await page.fill('#payload', ADV + 'wait 9\n');
  await quiet();
  await page.click('#presetSave');
  await wait(() => document.getElementById('presetSave').textContent.includes('Replace'));
  ok((await text('#presetMsg')).includes('exists') && JSON.parse(await get('/api/presets/p01')).text === ADV, 'same title: not replaced without asking');
  await page.click('#presetSave');
  await wait(() => document.getElementById('presetMsg').textContent.includes('in place of'));
  ok(JSON.parse(await get('/api/presets/p01')).text === ADV + 'wait 9\n' && JSON.parse(await get('/api/presets')).items.length === 3, 'second click replaces it, in the same place');
  await page.fill('#presetTitle', 'Hunt B');
  await page.fill('#payload', 'signal\nid\nbogus\n');
  await wait(() => document.getElementById('payloadIssues').textContent.includes('bogus'));
  await page.click('#presetSave');
  await wait(() => document.getElementById('presetMsg').textContent.includes('Not saved'));
  ok((await text('#presetMsg')).includes('errors') && JSON.parse(await get('/api/presets')).items.length === 3, 'a payload with an error is not stored');
  await page.click('#modeSteps');
  ok((await page.locator('#steps > li:nth-child(3) .iss').textContent()).includes('not a payload command'), 'the unknown command is marked on its step');

  // ---- refresh and restart: still there; load it; then apply it as a separate step
  await page.evaluate(() => { window.onbeforeunload = null; });
  page.once('dialog', d => d.accept());
  await open(pa);
  ok((await page.locator('#presetSel optgroup[label="Saved on this fox"] option').allTextContents()).join() === 'Hunt A', 'after a refresh the saved payload is listed');
  ok(JSON.stringify(await stepTexts()) === JSON.stringify(STARTER2), 'and the editor shows what the fox really has: the starter');
  await page.click('[data-tab=system]');
  await page.click('#restart');
  await page.click('#restart');
  await wait(() => document.getElementById('banner').textContent.includes('restarts'));
  await open(pa);
  await page.selectOption('#presetSel', { label: 'Hunt A' });
  sent.length = 0;
  await page.click('#presetLoad');
  await wait(() => document.getElementById('payload').value.includes('homing 4'));
  ok((await val('#payload')) === ADV + 'wait 9\n' && (await val('#presetTitle')) === 'Hunt A', 'after a restart: loaded back exactly as saved');
  ok((await get('/api/config.txt')) === cfgBefore && sent.every(x => x === 'POST /api/config/validate'), 'loading only checks the text: the fox\'s configuration is untouched');
  await wait(() => document.getElementById('saveMsg').textContent.includes('not on the fox yet'));
  ok(!(await page.isHidden('#savebar')) && (await text('#saveMsg')).includes('not on the fox yet'), 'the page says the change is not on the fox yet');
  await wait(() => !document.getElementById('save').disabled);
  await page.click('#save');
  await wait(() => document.getElementById('savebar').hidden);
  const applied = await get('/api/config.txt');
  ok(applied.includes('  repeat 3\n') && applied.includes('  homing 4\n') && applied.includes('  wait   5\n') && applied.includes('  wait 9\n'), '"Save to the fox" applies it: config.txt has the payload');
  ok(applied.includes('txEnable: false') && applied.trimEnd().endsWith('wait 9'), 'transmitting still off; the payload is still the last field of config.txt');
  ok(JSON.parse(await get('/api/presets/p01')).text === ADV + 'wait 9\n', 'the saved payload keeps its note although config.txt does not');
  st = await state();
  ok(st.rfOn === false && st.test === '', 'still RF off, nothing running');

  // ---- an edit that is saved nowhere is not thrown away without asking
  await page.selectOption('#addKind', 'id');
  await page.click('#addStep');
  await page.selectOption('#presetSel', 'starter');
  await page.click('#presetLoad');
  await wait(() => document.getElementById('presetLoad').textContent.includes('Replace'));
  ok((await stepTexts()).length > 6, 'loading over an unsaved edit asks first and leaves the editor alone');

  // ---- delete
  await page.selectOption('#presetSel', { label: 'Hunt A' });
  await page.click('#presetDel');
  ok((await text('#presetDel')).includes('Really delete'), 'Delete asks first');
  await page.click('#presetDel');
  await wait(() => document.getElementById('presetMsg').textContent.includes('deleted'));
  ok(JSON.parse(await get('/api/presets')).items.length === 2 && JSON.parse(await get('/api/presets/p01')).ok === false, 'deleted from the fox');
  await page.selectOption('#presetSel', 'starter');
  ok(await page.isDisabled('#presetDel'), 'a sample cannot be deleted');
  const noTok = await page.evaluate(() => fetch('/api/presets', { method: 'POST', body: 'title: X\nid\n' }).then(r => r.status));
  const badTok = await page.evaluate(() => fetch('/api/presets/starter', { method: 'DELETE', headers: { 'X-Fox-Token': 'forged' } }).then(r => r.status));
  ok(noTok === 403 && badTok === 403, 'saved payloads need the session token like every other change');

  // ---- narrow screen
  await page.setViewportSize({ width: 380, height: 800 });
  ok(await page.evaluate(() => document.documentElement.scrollWidth <= document.documentElement.clientWidth), 'phone width: the payload page does not scroll sideways');
  if (shots) await page.screenshot({ path: shots + '/rc4-2m-narrow.png', fullPage: true });
  await page.setViewportSize({ width: 1100, height: 1000 });

  // ================= a 2 m fox with an older drive: no demo files
  await page.evaluate(() => { window.onbeforeunload = null; });
  await open(pb);
  ok((await page.locator('#presetSel option').allTextContents()).length === 2, 'older drive: the samples are there');
  await page.selectOption('#presetSel', 'audio-demo');
  await wait(() => !document.getElementById('demoBox').hidden);
  ok((await text('#demoMsg')).includes('Not on the fox: demo.wav, demo.rtttl, demo.mod'), 'choosing the audio demo says which of its files are missing');
  await page.click('#presetLoad');
  await wait(() => document.getElementById('payloadIssues').textContent.includes('demo.mod'));
  const missingOpts = await page.locator('#steps li [data-p="File"]').evaluateAll(els => els.map(e => e.selectedOptions[0].textContent));
  ok(missingOpts.every(t => t.endsWith('(not on the fox)')), 'each file step says its file is not on the fox');
  ok((await page.locator('#steps .iss p.warn').count()) === 3, 'and the fox\'s warning stands under each of the three steps');
  const others = await page.locator('#steps li [data-p="File"]').first().locator('option').allTextContents();
  ok(others.includes('nokia.rtttl') && !others.includes('notes.txt'), 'the choices are the audio files that are there');
  if (shots) await page.screenshot({ path: shots + '/rc4-2m-demo-missing.png', fullPage: true });
  await page.click('#demoPut');
  await wait(() => document.getElementById('presetMsg').textContent.includes('Put on the fox'));
  await wait(() => document.getElementById('demoBox').hidden && !document.getElementById('steps').textContent.includes('not on the fox'));
  await wait(() => document.querySelectorAll('#steps .iss p.warn').length === 0);
  ok(true, 'after "Put the demo files on the fox": files resolved, warnings gone');
  const listed = JSON.parse(await get('/api/files')).files.map(f => f.name + ':' + f.size);
  ok(listed.includes('demo.wav:8044') && listed.includes('demo.rtttl:44') && listed.includes('demo.mod:2172') && listed.some(f => f.startsWith('nokia.rtttl')), 'the three files are on the fox, the existing ones untouched');

  // ================= a new 80 m fox
  await page.evaluate(() => { window.onbeforeunload = null; });
  await open(pc);
  ok((await text('#band')) === '80 m CW' && (await val('#fmFreq')) === '3.580', 'new 80 m fox: default frequency 3.580 MHz');
  ok(JSON.stringify(await stepTexts()) === JSON.stringify(['cwmsg1', 'wait 5', 'id', 'wait 20']), 'new 80 m fox: short CW-only starter');
  ok((await page.locator('#presetSel option').allTextContents()).join() === 'Starter: message and callsign', '80 m: no audio demo among the samples');
  const kinds = await page.locator('#addKind option').evaluateAll(els => els.map(e => e.value));
  ok(!kinds.includes('play') && !kinds.includes('random') && !kinds.includes('tone') && !kinds.includes('on') && kinds.includes('msg') && kinds.includes('wait'), '80 m: no audio or carrier steps to add');
  ok((await page.isHidden('#demoBox')) && (await page.isHidden('#tabFiles')), '80 m: no demo notice, no audio files page');
  const OLD80 = 'signal\ncwmsg1\nplay x.wav\nrepeat 2\n  id\nend\n';
  await page.click('#modeAdv');
  await page.fill('#payload', OLD80);
  await page.click('#modeSteps');
  await wait(() => document.getElementById('payloadIssues').textContent.includes('skipped on 80 m'));
  ok((await page.locator('#steps li [data-p="Text"]').evaluateAll(els => els.map(e => e.value))).join() === 'signal,play x.wav', 'an older 80 m payload with audio lines: shown as text, with the fox\'s remark, not removed');
  ok((await val('#payload')) === OLD80 && !(await page.isDisabled('#save')), 'and kept as it is');
  await page.fill('#presetTitle', 'Sprint 80');
  await page.click('#presetSave');
  await wait(() => document.getElementById('presetMsg').textContent.includes('Saved on the fox'));
  await page.evaluate(() => { window.onbeforeunload = null; });
  await open(pc);
  await page.selectOption('#presetSel', { label: 'Sprint 80' });
  await page.click('#presetLoad');
  await wait(() => document.getElementById('payload').value.includes('play x.wav'));
  ok((await val('#payload')) === OLD80, '80 m: saved payload back after a refresh, unchanged');
  st = await state();
  ok(st.rfOn === false && st.test === '' && st.txEnable === false, '80 m: RF off throughout');
  if (shots) await page.screenshot({ path: shots + '/rc4-80m-payload.png', fullPage: true });

  ok(errs.length === 0, 'no script errors in the page: ' + errs.join(' | '));
  await browser.close();
  console.log(n + ' payload browser checks passed');
})().catch(e => { console.error('FAIL ' + e.message); process.exit(1); });
