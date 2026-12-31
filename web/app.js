// SmartFOX web page. Talks only to the fox it was loaded from, over the
// typed API in src/api.cpp. Text from the fox is always set as text, never
// as markup.
(function () {
'use strict';
var $ = function (id) { return document.getElementById(id); };
var KEYS = ['txEnable', 'fmFreq', 'fmFreqList', 'fmOffset', 'txOffsetHz', 'freqCycleSec', 'cwWPM', 'cwFreq', 'cwVolume', 'modVolume',
  'cwMessage1', 'cwMessage2', 'cwMessage3', 'idCallsign', 'idIntervalMin', 'ardfSlot', 'ardfCycleMin', 'runWindow',
  'currentTime', 'batLowVolts', 'batCutoffVolts', 'sleepBetweenSlots', 'usbDisk'];
var BOOL = { txEnable: 1, sleepBetweenSlots: 1 };
var NUM = { freqCycleSec: 1, cwWPM: 1, cwVolume: 1, modVolume: 1, idIntervalMin: 1, ardfSlot: 1, ardfCycleMin: 1,
  batLowVolts: 1, batCutoffVolts: 1 };
var token = '', state = null, saved = null, dirty = false, valid = true, timer = 0, lost = 0, loading = false, cfgLoaded = false;
var cfgAsking = false;
// The revision of the settings the form was filled from. A save names it, and
// the fox writes nothing when it holds other settings by now.
var cfgRev = '';
// A request that writes config.txt is under way: one at a time, because a
// second one would name the revision from before the first. Given up after
// SAVE_MS, so that an answer that never comes does not lock the page.
var saving = false, SAVE_MS = 20000;
var rfSeq = 0, rfMine = false, rfMineRun = 0, rfMineToken = '', rfMineKey = '', rfStops = 0, rfStopping = null, pollSent = 0, pollShown = 0, pollBusy = false, pollAgain = false, rfKeepTimer = 0, hb = null, hbLast = 0, rfNote = '', rfSending = false, choices = null, choicesAsking = false;
// The antenna warning: acknowledged once per fox and browser session. It is
// a note that the warning was read, nothing more: it arms nothing.
var antAck = false, antKey = '', antMem = {}, antBack = null;
// The clock: set from this computer once per start of the fox, when the
// first status shows it missing or off.
var clk = { done: false, tries: 0, wait: false, err: '', up: -1 };
var SUGGEST = { cwMessage2: 'VVV VVV TEST', cwMessage3: 'MOE MOI MOS MOH MO5' };
var fileNames = null, payIssues = {}, foxPayload = '', foxFrom = '', presetList = null, fpNote = '', presetBase = null, demo = null, lastPlan = null, is80 = false, kindsFor = '';

function el(tag, cls, text) {
  var e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text != null) e.textContent = text;
  return e;
}

var NO_SESSION = 'This page has no session with the fox yet, because the fox\'s status could not be read. Nothing was sent. Your changes are still here: save again once the status at the top shows.';

// ms: give up after this long (the status and what an RF test needs must
// never wait on an answer that does not come; the browser has only a few
// connections to the fox).
function api(method, path, body, raw, ms) {
  var opt = { method: method, headers: {}, cache: 'no-store' }, giveUp = 0;
  if (ms && window.AbortController) {
    var ctl = new AbortController();
    opt.signal = ctl.signal;
    giveUp = setTimeout(function () { ctl.abort(); }, ms);
  }
  // Every change needs the session token, which arrives with the status.
  // Without it nothing is sent: no request with an empty token.
  if (method !== 'GET') {
    if (!token) return Promise.resolve({ ok: false, noSession: true, error: NO_SESSION, status: 0 });
    opt.headers['X-Fox-Token'] = token;
  }
  if (body != null) {
    opt.body = body;
    opt.headers['Content-Type'] = raw ? 'application/octet-stream' : 'text/plain';
  }
  var p = fetch(path, opt).then(function (r) {
    return r.text().then(function (t) {
      var j;
      try { j = JSON.parse(t); } catch (e) { j = { ok: false, error: 'unexpected answer from the fox (' + r.status + ')' }; }
      j.status = r.status;
      return j;
    });
  });
  if (giveUp) { var clear = function () { clearTimeout(giveUp); }; p.then(clear, clear); }
  return p;
}

// ------------------------------------------------------------- the form
// What stands in the form, by the names the fox gives its settings.
function fields() {
  var f = { payload: $('payload').value };
  KEYS.forEach(function (k) { f[k] = BOOL[k] ? $(k).checked : $(k).value; });
  return f;
}

// The settings f (fields(), or the fox's own) as config.txt.
function textOf(f) {
  var out = '';
  KEYS.forEach(function (k) {
    var v;
    if (BOOL[k]) v = f[k] ? 'true' : 'false';
    else v = String(f[k]).trim().replace(/[\r\n]/g, ' ');
    if (k === 'idCallsign') v = v.toUpperCase();
    if (BOOL[k] || (NUM[k] && /^-?[0-9.]+$/.test(v))) out += k + ': ' + v + '\n';
    else out += k + ': "' + v + '"\n';
  });
  // Where the saved payload was copied from (Setup, Field payload). The
  // fox keeps this note only while the payload is that very text.
  if (foxFrom) out += 'payloadFrom: "' + foxFrom + '"\n';
  out += 'payload: |\n';
  f.payload.split('\n').forEach(function (l) {
    l = l.replace(/\s+$/, '');
    if (l.trim()) out += '  ' + l + '\n';
  });
  return out;
}
function formText() { return textOf(fields()); }

// keep: the names of fields that stay as they are.
function fill(cfg, keep) {
  var stays = function (k) { return !!keep && keep.indexOf(k) >= 0; };
  var same = $('payload').value === cfg.payload;
  loading = true;
  KEYS.forEach(function (k) {
    if (stays(k)) return;
    if (BOOL[k]) $(k).checked = !!cfg[k];
    else $(k).value = cfg[k];
  });
  if (!stays('payload')) $('payload').value = cfg.payload;
  loading = false;
  suggestButtons();
  slotHint();
  // The same steps again are not drawn over the field somebody is typing in.
  if (!stays('payload') && !(same && $('steps').contains(document.activeElement))) renderSteps();
}

// The settings as the fox has them now (j: its answer), in the form and as
// what "unsaved" is measured against. asked: fields() when a save was sent.
// What was changed after that is not in its answer: it stays as it was typed,
// and is unsaved.
function takeSettings(j, asked) {
  var typed = fields();
  var keep = asked ? Object.keys(typed).filter(function (k) { return typed[k] !== asked[k]; }) : [];
  cfgRev = j.rev || '';
  foxPayload = j.cfg.payload;
  foxFrom = j.cfg.payloadFrom || '';
  fill(j.cfg, keep);
  var fox = fields();
  keep.forEach(function (k) { fox[k] = j.cfg[k]; });
  saved = textOf(fox);
  dirty = formText() !== saved;
  $('savebar').hidden = !dirty;
  showIssues(j.issues || []);
  if (j.plan) showPlan(j.plan);
  showField();
  if (dirty) validate();
}

function saveBusy(on) {
  saving = on;
  $('save').disabled = on || !valid;
  $('revert').disabled = on;
  showField();
}

// The suggested test texts are offered for an empty message only, and only
// put there by a click; saving is a second, separate step.
function suggestButtons() {
  var b = document.querySelectorAll('[data-suggest]');
  for (var i = 0; i < b.length; i++) b[i].hidden = String($(b[i].dataset.suggest).value).trim() !== '';
}

function showIssues(issues) {
  var slots = document.querySelectorAll('[data-issue]'), i;
  for (i = 0; i < slots.length; i++) slots[i].textContent = '';
  var bad = document.querySelectorAll('.bad');
  for (i = 0; i < bad.length; i++) bad[i].classList.remove('bad');
  var top = $('issuesTop'), pay = $('payloadIssues');
  top.textContent = '';
  pay.textContent = '';
  payIssues = {};
  var errors = 0;
  issues.forEach(function (it) {
    if (it.level === 'error') errors++;
    var key = it.key.split(':')[0], line = it.key.split(':')[1];
    var p = el('p', it.level, (line && line !== '0' ? 'Step ' + line + ': ' : '') + it.text);
    if (key === 'payload') {
      pay.appendChild(p);
      if (line && line !== '0') (payIssues[line] = payIssues[line] || []).push(it);
      if (it.level === 'error') $('payload').classList.add('bad');
      return;
    }
    var slot = document.querySelector('[data-issue="' + key + '"]');
    if (slot) {
      slot.appendChild(p);
      if (it.level === 'error' && $(key)) $(key).classList.add('bad');
    } else top.appendChild(p);
  });
  placeStepIssues();
  return errors;
}

function dur(ms) {
  if (ms < 1000) return ms + ' ms';
  var s = Math.round(ms / 100) / 10;
  if (s < 60) return s + ' s';
  s = Math.round(s); // first, or 119.6 s reads "1 min 60 s"
  return Math.floor(s / 60) + ' min ' + s % 60 + ' s';
}

function showPlan(plan) {
  var ol = $('plan');
  ol.textContent = '';
  plan.steps.forEach(function (s) {
    var li = el('li', 'k-' + s.kind + (s.rf ? ' tx' : ''));
    li.appendChild(el('span', '', s.text));
    li.appendChild(el('span', '', s.kind === 'loop' || s.kind === 'radio' || s.kind === 'skip' ? '' : (s.ms < 0 || (s.kind === 'file' && !s.ms) ? 'file length' : dur(s.ms))));
    ol.appendChild(li);
  });
  lastPlan = plan;
  $('planTotal').textContent = (plan.hasUnknown ? 'at least ' : '') + dur(plan.totalMs);
}

function applyResult(j) {
  var errors = showIssues(j.issues || []);
  if (j.plan) showPlan(j.plan);
  valid = !!j.ok;
  $('save').disabled = !valid || saving;
  $('saveMsg').textContent = valid ? 'Changes are not on the fox yet.' :
    errors + (errors === 1 ? ' problem' : ' problems') + ' to fix before saving.';
  $('saveMsg').className = valid ? '' : 'error';
}

function validate() {
  var text = formText();
  api('POST', '/api/config/validate', text).then(function (j) {
    if (text !== formText()) return; // typed on since
    if (j.issues) applyResult(j);
    else {
      $('saveMsg').textContent = j.error || 'The fox did not answer.';
      $('saveMsg').className = 'error';
      if (j.noSession) $('save').disabled = true;
    }
  }).catch(function () { $('saveMsg').textContent = 'The fox did not answer.'; });
}

function changed() {
  if (loading) return;
  dirty = formText() !== saved;
  if (state) { showRfTest(state); showTx(state); }
  showField();
  $('savebar').hidden = !dirty;
  suggestButtons();
  slotHint();
  demoBox();
  clearTimeout(timer);
  timer = setTimeout(validate, 350);
}

function slotHint() {
  var s = +$('ardfSlot').value, c = +$('ardfCycleMin').value;
  $('slotHint').textContent = s > 0 && c > 0 ?
    'This fox transmits during minute ' + s + ' of every ' + c + ' minutes.' + (s > c ? ' That minute never comes: the slot is larger than the cycle.' : '') :
    'No slot: the payload repeats all the time.';
}

// Fills the form from the fox. Unless asked for (Discard changes), an
// answer that arrives after the user has started editing is dropped: the
// form is never overwritten behind their back.
function loadConfig(discard) {
  var msg = $('configError');
  return api('GET', '/api/config', null, false, 4000).catch(function () {
    return { error: 'The fox did not answer.' };
  }).then(function (j) {
    if (!j.cfg) {
      msg.textContent = 'Could not read the settings. ' + (j.error || 'The fox returned no settings.');
      msg.hidden = false;
      return;
    }
    msg.hidden = true;
    if (dirty && !discard) return;
    cfgLoaded = true;
    takeSettings(j);
  });
}

// ------------------------------------------------- Setup: field payload
// What is saved on the fox as its payload, whether the fox is running it,
// and a way to put a saved payload or a sample there. The fox gets a copy
// (POST /api/config/payload); nothing here transmits or restarts anything.
function fieldChoices() {
  var sel = $('fpSel'), was = sel.value;
  while (sel.children.length > 1) sel.removeChild(sel.lastChild);
  var g1 = el('optgroup'), g2 = el('optgroup');
  g1.label = 'Samples for this fox';
  g2.label = 'Saved on this fox';
  (presetList || []).forEach(function (it) {
    var o = el('option', '', it.title);
    o.value = (it.builtin ? 'sample:' : 'saved:') + it.id;
    (it.builtin ? g1 : g2).appendChild(o);
  });
  if (g1.children.length) sel.appendChild(g1);
  if (g2.children.length) sel.appendChild(g2);
  sel.value = was;
  if (sel.selectedIndex < 0) sel.selectedIndex = 0;
  showField();
}
function showField() {
  if (!cfgLoaded) return;
  var text = foxPayload.trim(), lines = text ? text.split('\n').length : 0;
  var named = foxFrom ? foxFrom.slice(9) : '';
  $('fpSaved').textContent = !text ? 'no payload' : named ? '"' + named + '", copied from a sample or a saved payload' :
    'a custom payload (written or changed in the Payload editor)';
  $('fpCount').textContent = lines + (lines === 1 ? ' step' : ' steps');
  $('fpText').textContent = text;
  var run = $('fpRun'), sum = state && state.payloadSum;
  if (!sum) { run.textContent = ''; run.className = 'hint'; }
  else if (sum === textSum(text)) { run.textContent = 'This is also the payload the fox has loaded now.'; run.className = 'hint'; }
  else {
    run.textContent = 'The fox has not loaded it yet: it still has the payload it started with. Restart the fox (Backup & system) to use the saved one.';
    run.className = 'warn';
  }
  var pick = $('fpSel').value, busy = !!(state && state.test), noDrive = !!(state && state.storage !== 'fox');
  $('fpApply').disabled = !pick || dirty || saving || busy || noDrive || !token;
  var m = $('fpMsg');
  // The outcome of the last press stays until another choice is made.
  if (!pick || fpNote) { m.textContent = fpNote; m.className = /^Not saved/.test(fpNote) ? 'error' : 'hint'; return; }
  m.className = dirty || busy || noDrive ? 'error' : 'hint';
  m.textContent = dirty ? 'Save or discard your other changes first (the bar below): choosing a payload here does not include them.' :
    busy ? 'A test is running: stop it first.' :
    noDrive ? 'The computer holds the fox\'s drive: eject it first.' :
    'Replaces the payload saved on the fox with a copy of "' + $('fpSel').selectedOptions[0].textContent + '". The fox uses it after a restart. Nothing is transmitted.';
}
$('fpSel').addEventListener('change', function () { fpNote = ''; showField(); });
$('fpEdit').addEventListener('click', function () { show('payload'); });
$('fpApply').addEventListener('click', function () {
  var pick = $('fpSel').value;
  if (!pick || dirty || saving || !cfgLoaded) return;
  var asked = fields();
  fpNote = '';
  saveBusy(true);
  // base: the saved payload this page shows. The fox refuses if it has
  // another by now (another page, the drive).
  api('POST', '/api/config/payload', 'src=' + encodeURIComponent(pick) + '&base=' + textSum(foxPayload.trim()), false, SAVE_MS).then(function (j) {
    if (j.saved) {
      takeSettings(j, asked);
      $('fpSel').selectedIndex = 0;
      fpNote = 'Saved on the fox. It is used after a restart (Backup & system); until then the fox keeps the payload it started with. Nothing was transmitted.';
    } else {
      var why = j.error;
      if (!why && j.issues) {
        var e = j.issues.filter(function (i) { return i.level === 'error'; })[0];
        why = e ? e.text : 'the configuration has errors';
      }
      fpNote = 'Not saved, the fox\'s payload is as it was: ' + (why || 'the fox did not answer') + '.';
      if (j.status === 409) loadConfig(false);
    }
  }).catch(function () { fpNote = 'Not saved, as far as this page knows: the fox did not answer. Reload to see what is saved.'; })
    .then(function () { saveBusy(false); poll(); });
});

// --------------------------------------------------------------- status
function upText(s) {
  var h = Math.floor(s / 3600), m = Math.floor(s % 3600 / 60);
  return h ? h + ' h ' + m + ' min' : m ? m + ' min' : s + ' s';
}

function showState(s) {
  var first = !state, hadSession = !!token;
  state = s;
  token = s.token;
  // The session is there (again): check what was typed meanwhile, which
  // also enables Save.
  if (!hadSession && dirty) validate();
  is80 = s.band === '80m';
  if (kindsFor !== s.band) { kindsFor = s.band; addKinds(); renderSteps(); loadPresets(); }
  $('band').textContent = is80 ? '80 m CW' : '2 m FM';
  document.title = 'SmartFOX ' + (is80 ? '80 m' : '2 m') + (s.call ? ' ' + s.call : '');
  $('rf').textContent = s.testRf && s.rfOn ? 'RF TEST: ON AIR' : s.rfOn ? 'RF ON' : 'RF off';
  $('rf').className = 'rf ' + (s.testRf && s.rfOn ? 'test' : s.rfOn ? 'on' : 'off');
  antCheck(s);
  showRfTest(s);
  showTx(s);
  showField();
  clockAuto(s);
  $('sRf').textContent = s.rfOn ? 'On the air' : 'Off';
  $('sRfWhy').textContent = s.rfText + (s.benchLeft ? ' (' + s.benchLeft + ' s left)' : '') +
    (!s.txEnable ? '. Transmitting is not enabled (Setup).' : '');
  $('sFreq').textContent = s.freq;
  $('sCall').textContent = s.call || 'not set';
  // null = the fox has no valid reading. Shown as missing, never as 0.
  var hasBat = typeof s.bat === 'number' && isFinite(s.bat), hasTemp = typeof s.temp === 'number' && isFinite(s.temp);
  $('sBat').textContent = hasBat ? s.bat.toFixed(2) : '–';
  $('sBatHint').textContent = !hasBat ? 'No battery reading.' : s.bat < 1 ? 'No battery reading (USB power only?)' : '';
  $('sTemp').textContent = hasTemp ? s.temp.toFixed(1) : '–';
  $('sUp').textContent = upText(s.up);
  $('sVer').textContent = s.v;
  $('sChip').textContent = s.chip;
  $('sSerial').textContent = s.serial || 'none';
  $('sHeap').textContent = Math.round(s.heap / 1024) + ' KB';
  $('sBandSrc').textContent = s.bandForced ? 'the force80M override' : s.bandStrap ? 'the board (80 m)' : 'the board (2 m)';
  $('sStore').textContent = s.storage === 'fox' ? 'with the fox' : s.storage === 'computer' ? 'with the computer' : 'not usable';
  $('sClock').textContent = s.epoch > 0 ? new Date(s.epoch * 1000).toISOString().slice(0, 19).replace('T', ' ') : 'not set';
  $('sSched').textContent = s.inSchedule ? 'In its slot' : 'Waiting for its slot';
  $('sSchedHint').textContent = s.epoch > 0 ? 'Slots follow the clock.' : 'No clock: slots count from power-on.';
  var b = $('bootIssues');
  b.textContent = '';
  (s.bootIssues || []).forEach(function (it) { b.appendChild(el('p', 'banner ' + it.level, it.text)); });

  var msg = '';
  if (s.storage === 'computer') msg = 'The computer has the drive SMARTFOX. Eject it there and the fox restarts; until then this page cannot change settings or files.';
  else if (s.storage !== 'fox') msg = 'The fox cannot read its drive. It has changed nothing on it and does not transmit. Settings cannot be saved. See the Status page for the reason; recovery is described in docs/provisioning.md.';
  else if (s.restartNeeded) msg = 'Saved settings are waiting: restart the fox (Backup & system) to use them.';
  $('banner').textContent = msg;
  $('banner').hidden = !msg;

  var no2m = document.querySelectorAll('.only2m');
  for (var i = 0; i < no2m.length; i++) no2m[i].hidden = is80;
  $('tabFiles').hidden = is80;
  $('freqHint').textContent = is80 ? '80 m: 3.500 to 3.800 MHz in IARU Region 1 (up to 4.000 elsewhere). ARDF usually 3.510 to 3.600.' :
    '2 m: 144.000 to 146.000 MHz in IARU Region 1 (up to 148.000 elsewhere). ARDF usually 144.500 to 144.900.';
  $('cmdHelp').textContent = is80 ? 'Commands: cwmsg1, cwmsg2, cwmsg3, id, wait <seconds>, freq <MHz>, repeat <n> … end.' :
    'Commands: signal, nosignal, cwmsg1, cwmsg2, cwmsg3, id, wait <seconds>, tone <Hz> <ms>, ring, busy, congestion, play <file>, random <*.wav>, freq <MHz>, repeat <n> … end.';
  // First status, or the fox is back after a gap: load its settings, but
  // never over changes that have not been saved yet.
  // (While an RF test runs the fox serves its status only: the settings
  // are fetched when the test is over.)
  if (first && cfgLoaded && !s.testRf) {
    loadChoices();
    if (dirty) loadFiles();
    else loadConfig(false).then(loadFiles);
  } else if (!cfgLoaded && !s.testRf && !cfgAsking) {
    // Keep the first read and its retries from overlapping on a slow link.
    cfgAsking = true;
    loadChoices();
    var asked = function () { cfgAsking = false; };
    loadConfig(true).then(loadFiles).then(asked, asked);
  }
}

function poll() {
  // Answers can arrive in another order than they were asked for (two
  // connections have no order). One that was asked for before the one
  // shown now is older: dropped.
  // One status request at a time, and none that waits for ever: a status
  // that is slow to come must not use up the browser's connections to the
  // fox, which the reports of a running RF test and STOP need as well.
  if (pollBusy) { pollAgain = true; return; }
  pollBusy = true;
  var mine = ++pollSent;
  var next = function () { pollBusy = false; if (pollAgain) { pollAgain = false; poll(); } };
  api('GET', '/api/state', null, false, 4000).then(function (s) {
    if (!s.token) throw s.status === 200 ? 'unreadable' : 'none';
    lost = 0;
    if (mine < pollShown) return;
    pollShown = mine;
    showState(s);
  }).catch(function (why) {
    if (why === 'unreadable') {
      // The fox answers, but what it sends cannot be read. Without the
      // status there is no session, so nothing can be saved: say so.
      $('rf').textContent = 'status unreadable';
      $('rf').className = 'rf off';
      $('banner').textContent = 'The fox answers, but its status cannot be read (a fault in its firmware). Settings cannot be saved from this page until it can. What you have typed here is kept.';
      $('banner').hidden = false;
      // Reading the settings needs no session: show them, so that the form
      // is not empty and what is typed starts from the fox's real values.
      if (!cfgLoaded) loadConfig(true);
      return;
    }
    if (++lost < 3) return;
    $('rf').textContent = 'no connection';
    $('rf').className = 'rf off';
    $('banner').textContent = 'The fox does not answer. Is it still plugged in? This page reconnects by itself.';
    $('banner').hidden = false;
    state = null;
  }).then(next, next);
}


// ------------------------------------------------------ the step editor
// The text in #payload is the payload. The Steps view shows the same lines
// and changes one line at a time. A line it has no form for (an older
// command, a note, unusual spacing) is shown as text and stays as typed.
var KINDS = [
  ['msg', 'Send a message in Morse', 0],
  ['id', 'Send the callsign in Morse', 0],
  ['wait', 'Wait', 0],
  ['on', 'Carrier on', 1],
  ['off', 'Carrier off', 1],
  ['play', 'Play an audio file', 1],
  ['random', 'Play a random audio file', 1],
  ['tone', 'Tone', 1],
  ['repeat', 'Repeat the steps up to "End of repeat"', 0],
  ['end', 'End of repeat', 0],
  ['freq', 'Change frequency', 0],
  ['raw', 'Other command or note (text)', 0]
];

function parseStep(text) {
  var m;
  if ((m = /^cwmsg([123])$/.exec(text))) return { k: 'msg', a: [m[1]] };
  if (text === 'id') return { k: 'id', a: [] };
  if ((m = /^wait (\d{1,4})$/.exec(text))) return { k: 'wait', a: [m[1]] };
  if ((m = /^repeat (\d{1,4})$/.exec(text))) return { k: 'repeat', a: [m[1]] };
  if (text === 'end') return { k: 'end', a: [] };
  if ((m = /^freq ([0-9.]{1,10})$/.exec(text))) return { k: 'freq', a: [m[1]] };
  if (!is80) {
    if (text === 'signal') return { k: 'on', a: [] };
    if (text === 'nosignal') return { k: 'off', a: [] };
    if ((m = /^play ([^\s#]+)$/.exec(text))) return { k: 'play', a: [m[1]] };
    if ((m = /^random \*\.(wav|rtttl|mod)$/.exec(text))) return { k: 'random', a: [m[1]] };
    if ((m = /^tone (\d{1,5}) (\d{1,5})$/.exec(text))) return { k: 'tone', a: [m[1], m[2]] };
  }
  return { k: 'raw', a: [text] };
}

function stepText(k, a) {
  switch (k) {
    case 'msg': return 'cwmsg' + a[0];
    case 'id': return 'id';
    case 'wait': return 'wait ' + a[0];
    case 'on': return 'signal';
    case 'off': return 'nosignal';
    case 'play': return 'play ' + a[0];
    case 'random': return 'random *.' + a[0];
    case 'tone': return 'tone ' + a[0] + ' ' + a[1];
    case 'repeat': return 'repeat ' + a[0];
    case 'end': return 'end';
    case 'freq': return 'freq ' + a[0];
  }
  return a[0];
}

function stepDefault(k, old) {
  switch (k) {
    case 'msg': return ['1'];
    case 'wait': return ['5'];
    case 'play': return [fileNames && fileNames.length ? fileNames[0] : 'demo.wav'];
    case 'random': return ['wav'];
    case 'tone': return ['800', '500'];
    case 'repeat': return ['2'];
    case 'freq': return [String($('fmFreq').value).trim()];
    case 'raw': return [old];
  }
  return [];
}

function addKinds() {
  var sel = $('addKind');
  sel.textContent = '';
  KINDS.forEach(function (k) {
    if (k[2] && is80) return;
    var o = el('option', '', k[1]);
    o.value = k[0];
    sel.appendChild(o);
  });
}

function payLines() { return $('payload').value.split('\n'); }
function setLine(i, indent, text) {
  var a = payLines();
  a[i] = indent + text.replace(/[\r\n]/g, ' ');
  $('payload').value = a.join('\n');
  changed();
}

function field(label, value, type, onInput) {
  var l = el('label', '', label), f = el('input');
  f.dataset.p = label;
  if (type === 'number') { f.type = 'number'; f.min = '0'; f.inputMode = 'numeric'; }
  f.value = value;
  f.addEventListener('input', function () { onInput(f.value); });
  l.appendChild(f);
  return l;
}

function choice(label, value, options, onChange) {
  var l = el('label', '', label), f = el('select');
  f.dataset.p = label;
  options.forEach(function (o) {
    var op = el('option', '', o[1]);
    op.value = o[0];
    f.appendChild(op);
  });
  f.value = value;
  f.addEventListener('change', function () { onChange(f.value); });
  l.appendChild(f);
  return l;
}

function opButton(text, label, fn, off) {
  var b = el('button', '', text);
  b.type = 'button';
  b.setAttribute('aria-label', label);
  b.title = label;
  b.disabled = !!off;
  b.addEventListener('click', fn);
  return b;
}

// focus: [line index, which control] to put the keyboard back after a move.
function renderSteps(focus) {
  var ol = $('steps'), a = payLines(), shown = [], depth = 0, n = 0, i;
  ol.textContent = '';
  for (i = 0; i < a.length; i++) if (a[i].trim()) shown.push(i);
  if (!shown.length) ol.appendChild(el('li', 'note', 'No steps yet. Add one below, or load a saved payload above.'));
  shown.forEach(function (idx, pos) {
    var indent = /^\s*/.exec(a[idx])[0], text = a[idx].trim(), note = text.charAt(0) === '#';
    var st = parseStep(text), li = el('li', note ? 'note' : ''), line = el('div', 'line'), ops = el('div', 'ops');
    if (st.k === 'end' && depth > 0) depth--;
    li.style.marginLeft = Math.min(depth, 6) * 14 + 'px';
    if (st.k === 'repeat') depth++;
    if (!note) { n++; li.dataset.n = n; line.appendChild(el('b', '', n + '.')); }
    li.dataset.i = idx;

    function put(args) { st.a = args; setLine(idx, indent, stepText(st.k, st.a)); }
    var kinds = KINDS.filter(function (k) { return !(k[2] && is80); }).map(function (k) { return [k[0], k[1]]; });
    var ks = choice('', st.k, kinds, function (k) {
      setLine(idx, indent, stepText(k, stepDefault(k, text)));
      renderSteps([idx, 'kind']);
    });
    ks.lastChild.setAttribute('aria-label', (note ? 'Note' : 'Step ' + n) + ': what it does');
    ks.lastChild.dataset.f = 'kind';
    line.appendChild(ks);

    if (st.k === 'msg') line.appendChild(choice('Message', st.a[0], [['1', 'Message 1'], ['2', 'Message 2'], ['3', 'Message 3']], function (v) { put([v]); }));
    else if (st.k === 'wait') line.appendChild(field('Seconds', st.a[0], 'number', function (v) { put([v]); }));
    else if (st.k === 'repeat') line.appendChild(field('Times', st.a[0], 'number', function (v) { put([v]); }));
    else if (st.k === 'freq') line.appendChild(field('MHz', st.a[0], 'text', function (v) { put([v.trim()]); }));
    else if (st.k === 'random') line.appendChild(choice('Kind', st.a[0], [['wav', 'Any WAV file'], ['rtttl', 'Any RTTTL ringtone'], ['mod', 'Any MOD file']], function (v) { put([v]); }));
    else if (st.k === 'tone') {
      line.appendChild(field('Hz', st.a[0], 'number', function (v) { put([v, st.a[1]]); }));
      line.appendChild(field('Milliseconds', st.a[1], 'number', function (v) { put([st.a[0], v]); }));
    } else if (st.k === 'play') {
      if (!fileNames) line.appendChild(field('File', st.a[0], 'text', function (v) { put([v.trim()]); }));
      else {
        var opts = fileNames.map(function (f) { return [f, f]; });
        var have = fileNames.some(function (f) { return f.toLowerCase() === st.a[0].toLowerCase(); });
        if (!have) opts.unshift([st.a[0], st.a[0] + ' (not on the fox)']);
        line.appendChild(choice('File', st.a[0], opts, function (v) { put([v]); renderSteps([idx, 'kind']); }));
        if (have) line.lastChild.lastChild.value = fileNames.filter(function (f) { return f.toLowerCase() === st.a[0].toLowerCase(); })[0];
      }
    } else if (st.k === 'raw') line.appendChild(field(note ? 'Note' : 'Text', text, 'text', function (v) { put([v.trim()]); }));

    function move(by) {
      var b = payLines(), other = shown[pos + by], t = b[idx];
      b[idx] = b[other];
      b[other] = t;
      $('payload').value = b.join('\n');
      changed();
      renderSteps([other, by < 0 ? 'up' : 'down']);
    }
    var up = opButton('↑', 'Move ' + (note ? 'this note' : 'step ' + n) + ' up', function () { move(-1); }, pos === 0);
    var down = opButton('↓', 'Move ' + (note ? 'this note' : 'step ' + n) + ' down', function () { move(1); }, pos === shown.length - 1);
    var del = opButton('✕', 'Delete ' + (note ? 'this note' : 'step ' + n), function () {
      var b = payLines();
      b.splice(idx, 1);
      $('payload').value = b.join('\n');
      changed();
      renderSteps([shown[pos + 1] != null ? idx : shown[pos - 1], 'del']);
    });
    up.dataset.f = 'up';
    down.dataset.f = 'down';
    del.dataset.f = 'del';
    ops.appendChild(up);
    ops.appendChild(down);
    ops.appendChild(del);
    line.appendChild(ops);
    li.appendChild(line);
    li.appendChild(el('div', 'iss'));
    ol.appendChild(li);
  });
  placeStepIssues();
  if (focus) {
    var row = ol.querySelector('li[data-i="' + focus[0] + '"]');
    var t = row && row.querySelector('[data-f="' + focus[1] + '"]');
    if (t && t.disabled) t = row.querySelector('[data-f="kind"]');
    if (t) t.focus();
    else $('addKind').focus();
  }
}

// Puts what the fox says about a step under that step.
function placeStepIssues() {
  var rows = $('steps').children;
  for (var i = 0; i < rows.length; i++) {
    var box = rows[i].querySelector('.iss'), list = payIssues[rows[i].dataset.n] || [], bad = false;
    if (!box) continue;
    box.textContent = '';
    list.forEach(function (it) { box.appendChild(el('p', it.level, it.text)); if (it.level === 'error') bad = true; });
    rows[i].classList.toggle('bad', bad);
  }
}

$('addStep').addEventListener('click', function () {
  var k = $('addKind').value, b = payLines();
  while (b.length && !b[b.length - 1].trim()) b.pop();
  b.push(stepText(k, stepDefault(k, '')));
  $('payload').value = b.join('\n') + '\n';
  changed();
  renderSteps([b.length - 1, 'kind']);
});

function mode(steps) {
  $('modeSteps').setAttribute('aria-selected', steps ? 'true' : 'false');
  $('modeAdv').setAttribute('aria-selected', steps ? 'false' : 'true');
  $('stepsView').hidden = !steps;
  $('advView').hidden = steps;
  if (steps) renderSteps();
}

// ------------------------------------------------------- saved payloads
// Kept on the fox. Loading one fills the editor and nothing else.
function presetMsg(text, bad) {
  $('presetMsg').textContent = text;
  $('presetMsg').className = bad ? 'error' : 'hint';
}

function selectedPreset() {
  var o = $('presetSel').selectedOptions[0];
  return o ? { id: o.value, title: o.textContent, builtin: o.dataset.b === '1' } : null;
}

function loadPresets(select) {
  return api('GET', '/api/presets').then(function (j) {
    if (!j.items) return;
    var sel = $('presetSel'), was = select || sel.value;
    sel.textContent = '';
    var g1 = el('optgroup'), g2 = el('optgroup');
    g1.label = 'Samples';
    g2.label = 'Saved on this fox';
    j.items.forEach(function (it) {
      var o = el('option', '', it.title);
      o.value = it.id;
      o.dataset.b = it.builtin ? '1' : '';
      (it.builtin ? g1 : g2).appendChild(o);
    });
    sel.appendChild(g1);
    if (g2.children.length) sel.appendChild(g2);
    if (was) sel.value = was;
    if (!sel.value && sel.options.length) sel.selectedIndex = 0;
    demo = j.demo;
    presetList = j.items;
    fieldChoices();
    if (!j.stored) presetMsg('The computer holds the fox\'s drive, so saved payloads cannot be read or stored now. The samples still work.', false);
    presetButtons();
    demoBox();
  });
}

function presetButtons() {
  var p = selectedPreset();
  $('presetDel').disabled = !p || p.builtin;
  $('presetDel').dataset.sure = '';
  $('presetDel').textContent = 'Delete';
  $('presetLoad').dataset.sure = '';
  $('presetLoad').textContent = 'Load into the editor';
}

// The audio demo needs its three files. Say which are missing; never
// pretend they are there.
function demoBox() {
  var p = selectedPreset(), uses = /^\s*play demo\.(wav|rtttl|mod)\s*$/m.test($('payload').value) || (p && p.id === 'audio-demo');
  var missing = demo && demo.supported && demo.known ? demo.files.filter(function (f) { return !f.present; }).map(function (f) { return f.name; }) : [];
  $('demoBox').hidden = !(uses && missing.length);
  $('demoMsg').textContent = 'The audio demo plays demo.rtttl, demo.wav and demo.mod. Not on the fox: ' + missing.join(', ') + '. Those steps play nothing until the files are there.';
}

$('presetSel').addEventListener('change', function () { presetButtons(); demoBox(); presetMsg(''); });

$('presetLoad').addEventListener('click', function () {
  var p = selectedPreset(), b = this, cur = $('payload').value.trim();
  if (!p) return;
  // Something in the editor that is neither on the fox nor saved: ask first.
  if (cur && cur !== foxPayload.trim() && (presetBase == null || cur !== presetBase.trim()) && b.dataset.sure !== '1') {
    b.dataset.sure = '1';
    b.textContent = 'Replace what is in the editor';
    presetMsg('The editor holds a payload that is not saved anywhere. Click again to replace it, or save it under a title first.', false);
    return;
  }
  api('GET', '/api/presets/' + encodeURIComponent(p.id)).then(function (j) {
    presetButtons();
    if (j.text == null) { presetMsg(j.error || 'The fox did not answer.', true); return; }
    presetBase = j.text;
    $('payload').value = j.text;
    $('presetTitle').value = j.builtin ? '' : j.title;
    renderSteps();
    changed();
    presetMsg('"' + j.title + '" is in the editor. Nothing has changed on the fox: it sends this only after "Save to the fox"' + (dirty ? ' (bottom of the page).' : '; it is the payload the fox has now.'), false);
  });
});

$('presetTitle').addEventListener('input', function () { $('presetSave').dataset.over = ''; $('presetSave').textContent = 'Save the editor\'s payload under this title'; });

$('presetSave').addEventListener('click', function () {
  var b = this, title = $('presetTitle').value.trim(), text = $('payload').value.replace(/\r/g, '');
  if (!title) { presetMsg('Give the payload a title first.', true); $('presetTitle').focus(); return; }
  var over = b.dataset.over === title;
  api('POST', '/api/presets' + (over ? '?overwrite=1' : ''), 'title: ' + title + '\n' + text).then(function (j) {
    b.dataset.over = '';
    b.textContent = 'Save the editor\'s payload under this title';
    if (j.ok) {
      presetBase = text;
      presetMsg('Saved on the fox as "' + j.title + '"' + (j.replaced ? ', in place of the earlier one' : '') + '. The fox\'s own configuration is unchanged.', false);
      loadPresets(j.id);
      loadChoices();
    } else if (j.exists) {
      b.dataset.over = title;
      b.textContent = 'Replace the saved "' + title + '"';
      presetMsg('A saved payload with this title exists. Click again to replace it, or change the title.', true);
    } else presetMsg('Not saved: ' + j.error, true);
  }).catch(function () { presetMsg('Not saved: the fox did not answer.', true); });
});

$('presetDel').addEventListener('click', function () {
  var p = selectedPreset(), b = this;
  if (!p || p.builtin) return;
  if (b.dataset.sure !== '1') { b.dataset.sure = '1'; b.textContent = 'Really delete "' + p.title + '"?'; return; }
  api('DELETE', '/api/presets/' + encodeURIComponent(p.id)).then(function (j) {
    presetMsg(j.ok ? '"' + p.title + '" deleted. The editor and the fox\'s configuration are unchanged.' : 'Not deleted: ' + j.error, !j.ok);
    loadPresets();
    loadChoices();
  });
});

$('demoPut').addEventListener('click', function () {
  api('POST', '/api/demo-files', '').then(function (j) {
    presetMsg(j.ok ? (j.written.length ? 'Put on the fox: ' + j.written.join(', ') + '.' : 'Nothing written.') + (j.kept.length ? ' Already there and left as they are: ' + j.kept.join(', ') + '.' : '') : 'Not written: ' + j.error, !j.ok);
    loadPresets();
    var f = loadFiles();
    if (f) f.then(validate);
  });
});

// ------------------------------------------------ the antenna warning
function antStored(key) {
  try { if (window.sessionStorage.getItem(key) === '1') return true; } catch (e) { /* storage not available */ }
  return antMem[key] === true;
}
function antStore(key) {
  antMem[key] = true;
  try { window.sessionStorage.setItem(key, '1'); } catch (e) { /* kept for this page only */ }
}
var ANT_BEHIND = ['header', 'nav', 'main', 'footer'];
function antOpen() {
  var m = $('antModal');
  if (!m.hidden) return;
  antBack = document.activeElement;
  ANT_BEHIND.forEach(function (t) { var e = document.querySelector(t); if (e) e.inert = true; });
  m.hidden = false;
  $('antOk').focus();
}
// Shown once the fox is known (the note is kept per fox), for a firmware
// that can transmit from this page.
function antCheck(s) {
  if (!s.rfCap) return;
  var key = 'smartfox.antenna.v1.' + s.chip;
  if (key === antKey) return;
  antKey = key;
  antAck = antStored(key);
  if (!antAck) antOpen();
}
// Acknowledging closes the message and lets the Transmit buttons be used.
// It sends nothing to the fox.
$('antOk').addEventListener('click', function () {
  antAck = true;
  if (antKey) antStore(antKey);
  $('antModal').hidden = true;
  ANT_BEHIND.forEach(function (t) { var e = document.querySelector(t); if (e) e.inert = false; });
  if (antBack && antBack.focus && document.contains(antBack) && antBack !== document.body) antBack.focus();
  else tabs[0].focus();
  if (state) showRfTest(state);
});
// The keyboard stays inside the message while it is open.
$('antModal').addEventListener('keydown', function (e) {
  if (e.key === 'Tab') { e.preventDefault(); $('antOk').focus(); }
});

// ------------------------------------------------------------ the clock
function clockMsg(text, bad) {
  $('clockMsg').textContent = text;
  $('clockMsg').className = bad ? 'error' : 'hint';
}
function nowEpoch() { return Math.floor(Date.now() / 1000); }
function epochUsable(e) { return e > 1704067200 && e < 4102444800; } // 2024 .. 2100, as the fox checks

function clockAuto(s) {
  // A fox that has restarted has lost its clock: once more for that start.
  if (clk.up >= 0 && s.up + 5 < clk.up) clk = { done: false, tries: 0, wait: false, err: '', up: s.up };
  clk.up = s.up;
  if (clk.done || clk.wait) return;
  var now = nowEpoch();
  if (!epochUsable(now)) {
    clk.done = true;
    clockMsg('This computer\'s clock looks wrong, so the fox\'s clock was not set from it.', true);
    return;
  }
  if (s.epoch > 0 && Math.abs(s.epoch - now) <= 2) {
    clk.done = true; // right already (or just set): nothing is sent
    return;
  }
  // Not while the fox transmits or tests; looked at again with a later status.
  if (s.rfOn || s.test || s.busy || s.testRf) return;
  if (clk.tries >= 3) {
    clk.done = true;
    clockMsg('The clock could not be set automatically (' + clk.err + '). Use the button.', true);
    return;
  }
  clk.tries++;
  clk.wait = true;
  var was = s.epoch;
  api('POST', '/api/time', 'epoch=' + nowEpoch() + '&auto=1').then(function (j) {
    clk.wait = false;
    if (j.ok) {
      clk.done = true;
      clockMsg(was > 0 ? 'The fox\'s clock was off: set from this computer when the page opened.' : 'Set from this computer when the page opened.', false);
      poll();
    } else clk.err = j.error || 'refused';
  }).catch(function () { clk.wait = false; clk.err = 'the fox did not answer'; });
}

// ------------------------------------------------------------- RF tests
// In every firmware that can transmit from this page (rfCap). Nothing is
// sent to the fox unless a "Transmit" button is pressed; one press, one
// request. A reload forgets everything: this page then neither starts nor
// keeps alive anything, and a test that was running ends by itself.
var RF_WHAT = { id: 'callsign', cwmsg1: 'message 1', cwmsg2: 'message 2', cwmsg3: 'message 3', payload: 'full payload, one pass', file: 'one audio file' };

function selectedChoice() {
  var v = $('rfPay').value, items = choices ? choices.items : [];
  for (var i = 0; i < items.length; i++) if (items[i].src === v) return items[i];
  return null;
}

// What can be tested: read from the fox, never while an RF test runs.
function loadChoices() {
  if (choicesAsking || !state || !state.rfCap || state.testRf) return;
  choicesAsking = true;
  var done = function () { choicesAsking = false; };
  api('GET', '/api/test/choices').then(function (j) {
    if (!j.items) return;
    choices = j;
    var sel = $('rfPay'), was = sel.value;
    sel.textContent = '';
    var groups = { active: ['Running on this fox', null], sample: ['Samples', null], saved: ['Saved on this fox', null] };
    j.items.forEach(function (it) {
      var g = groups[it.group];
      if (!g) return;
      if (!g[1]) { g[1] = el('optgroup'); g[1].label = g[0]; sel.appendChild(g[1]); }
      var o = el('option', '', it.title + (it.rf ? '' : ' (cannot be sent in an RF test)'));
      o.value = it.src;
      g[1].appendChild(o);
    });
    if (was) sel.value = was;
    if (!sel.value && sel.options.length) sel.selectedIndex = 0;
    $('rfCall').textContent = j.call || 'not set';
    for (var i = 0; i < 3; i++) $('rfM' + (i + 1)).textContent = j.msgs[i] || 'empty';
    if (state) showRfTest(state);
  }).then(done, done);
}

// The payload text as the fox has it saved, and its name for the fox
// (FNV-1a over its UTF-8 bytes, as src/api.cpp counts it).
function textSum(t) {
  var b = new TextEncoder().encode(t), h = 2166136261;
  for (var i = 0; i < b.length; i++) { h ^= b[i]; h = Math.imul(h, 16777619) >>> 0; }
  return ('0000000' + h.toString(16)).slice(-8);
}
function payloadUnsaved() { return $('payload').value.trim() !== foxPayload.trim(); }

// The transmitter's tuning in words: the channel, the correction in use,
// what the radio chip is asked for.
function offText(hz) { return (hz > 0 ? '+' : '') + hz + ' Hz'; }
function showTx(s) {
  var t = s.tx, info = $('txInfo');
  if (!t || !t.applies) { info.textContent = ''; return; }
  var txt = !t.ok ? 'The fox could not use its TX frequency offset with this channel: it is tuned to the channel itself and does not transmit.' :
    t.offsetHz === 0 ? 'In use since the fox started: no correction. The radio chip is asked for ' + t.setpoint + ' MHz.' :
    'In use since the fox started: ' + offText(t.offsetHz) + '. For the channel ' + t.nominal + ' MHz the radio chip is asked for ' + t.setpoint + ' MHz (a setting, not a measured frequency).';
  var typed = String($('txOffsetHz').value).trim();
  if (cfgLoaded && /^[+-]?[0-9]+$/.test(typed) && parseInt(typed, 10) !== t.offsetHz)
    txt += ' The value in the field (' + offText(parseInt(typed, 10)) + ') is used once it is saved and the fox has restarted.';
  info.textContent = txt;
}

function rfAvailable(kind) {
  if (kind === 'payload') { var c = selectedChoice(); return !!(c && c.rf); }
  if (!choices) return true;
  if (kind === 'id') return !!choices.call;
  return !!choices.msgs[+kind.slice(5) - 1];
}

function showRfTest(s) {
  var cap = !!s.rfCap, live = !!s.testRf, running = !!s.test, i;
  $('rfBox').hidden = !cap;
  $('rfNo').hidden = cap;
  if (!cap) {
    $('rfNo').textContent = s.rf === 'inhibit' ?
      'This is the bench firmware with the transmitter locked off. It cannot transmit, so there is no RF test here. To test on the air or on a dummy load, install the regular SmartFOX firmware.' :
      'This firmware has no RF tests.';
    return;
  }
  rfSeq = s.rfSeq;
  $('rfFreq').textContent = s.txFreq || s.freq;
  $('payRf').hidden = false;
  $('rfWho').textContent = s.rfManual ? 'This bench firmware never transmits by itself.' : 'While a computer is on the USB cable the fox does not transmit by itself.';
  // This page's own test: the one the fox names with the number this page
  // started it with. A status from before the fox accepted it (rfSeq not
  // yet past that number) says nothing about it: such an answer can arrive
  // late, and must not stop this page reporting in. Any later status that
  // does not name this test ends it for this page: it is over, another one
  // runs, or the fox has restarted (another session).
  // Only the fox's own "accepted" answer to this page's request makes a
  // test this page's (the click handler). The status never does: its
  // number and token are the same for every open page, so a page whose
  // request was refused, or got no answer, could take another page's test
  // for its own and keep it running.
  if (rfMine && s.token !== rfMineToken) rfDisown();
  if (rfMine && s.rfSeq > rfMineRun && !(live && s.rfRun === rfMineRun)) rfDisown();
  var stale = rfMine && !(live && s.rfRun === rfMineRun); // from before this page's test
  if (stale) return;
  var fault = s.rfOff === false;
  $('rfFault').hidden = !fault;
  var idle = s.rf === 'manual' || s.rf === 'usb';
  var can = antAck && !running && !fault && idle && s.storage === 'fox' && !rfSending;
  var b = document.querySelectorAll('[data-rftest]');
  for (i = 0; i < b.length; i++) b[i].disabled = !can || !rfAvailable(b[i].dataset.rftest);
  // STOP also ends a test without RF that something else started.
  $('rfStop').disabled = !running;
  var st = $('rfStatus');
  // "Transmitting" only when the fox says its transmitter is switched on
  // for the test, not for a request it has merely accepted.
  var onAir = live && s.rfOn;
  st.className = 'txstate' + (onAir ? ' live' : '');
  var whatNow = s.test === 'file' ? 'audio file ' + (s.testFile || '') : (RF_WHAT[s.test] || s.test);
  st.textContent = onAir ? 'TRANSMITTING: ' + whatNow + ', about ' + s.rfPass + ' s in all, to its end. STOP ends it now.' :
    live ? 'Accepted, not transmitting yet: ' + whatNow : 'TX off';
  var c = selectedChoice();
  $('rfPayWhy').textContent = !choices ? '' : !c ? 'No payload to test.' :
    c.rf ? 'One pass of "' + c.title + '". Choosing it changes nothing on the fox.' :
    '"' + c.title + '" cannot be sent in an RF test: ' + c.why + '. Nothing of it is sent.';
  // The payload editor's own button: the same test, the same state.
  var unsaved = payloadUnsaved(), empty = !foxPayload.trim();
  $('payRfFull').disabled = !can || unsaved || empty || !cfgLoaded;
  $('payRfStop').disabled = !running;
  $('payRfStatus').className = st.className;
  $('payRfStatus').textContent = st.textContent;
  var m = $('rfMsg');
  if (live) m.textContent = rfMine ? 'Started from this page. STOP ends it now.' :
    rfNote + (rfStopping || /^STOP/.test(rfNote) ? '' : 'This test was not started from this page as it is now, so nothing keeps it alive: it ends within ' + s.rfKeep + ' s. STOP ends it now.');
  else if (running) m.textContent = 'A test without RF (' + s.test + ') is running; it was not started from this page. STOP ends it.';
  else if (!antAck) m.textContent = 'Read the antenna message first.';
  else if (!idle) m.textContent = 'An RF test is not possible now: ' + s.rfText + '.';
  else if (s.storage !== 'fox') m.textContent = 'An RF test is not possible while the fox does not hold its drive.';
  else m.textContent = rfNote + (s.rfEnd ? 'Last RF test: ' + s.rfEnd + '.' : 'No RF test since the fox started.');
  // What the fox did for the test asked for last. Anything short of
  // "carrier on, elements keyed, chip confirms" is said as a fault.
  var d = $('rfDid'), L = s.rfLast, bad = false, t = '';
  if (L && !(live && !L.started)) {
    var what = L.kind === 'file' ? 'audio file ' + (L.file || '') : (RF_WHAT[L.kind] || L.kind);
    if (!L.started) {
      bad = true;
      t = 'The fox accepted the test (' + what + ') and then did not start it: ' + (L.why || 'no reason given') + '. Nothing was transmitted.';
    } else {
      t = (live ? 'This test (' : 'That test (') + what + '): transmitter switched on for ' + (L.carrierMs / 1000).toFixed(1) + ' s' +
        (L.kind === 'file' ? '. ' : ', ' + L.keyed + ' Morse elements keyed. ');
      if (L.chip === 'on') t += 'The radio chip\'s registers read "output on" (that is the chip\'s setting, not a measurement of RF).';
      else if (L.chip === 'keyed') t += 'The radio chip is not read back on 80 m, where the carrier is keyed.';
      else if (L.chip === 'off') { bad = true; t += 'THE RADIO CHIP\'S REGISTERS READ "OUTPUT NOT ON".'; }
      else if (L.chip === 'unread') { bad = true; t += 'The radio chip did not answer when asked whether its output was on.'; }
      else if (!live) { bad = true; t += 'The transmitter was never switched on: nothing was sent (an empty message, or stopped at once).'; }
      if (!live && (L.chip === 'on' || L.chip === 'keyed') && !L.keyed && L.kind !== 'payload' && L.kind !== 'file' && s.rfEnd === 'finished') { bad = true; t += ' No Morse element was keyed.'; }
      // Sent to its end, or ended by something. Only "finished" is the
      // end of what was to be sent; the fox ending a test itself because a
      // step or a file did not finish is a fault, never the normal end.
      if (!live) {
        if (s.rfEnd === 'finished') t += ' It was sent to its end, once.';
        else if (/a fault/.test(s.rfEnd || '')) { bad = true; t += ' IT WAS NOT SENT TO ITS END: the fox ended it itself (' + s.rfEnd + ').'; }
        else t += ' It was not sent to its end (' + (s.rfEnd || 'ended') + ').';
        // Where it was and what the fox saw of this page, when it did not
        // get to its end: the fox's own counters, nothing measured here.
        if (s.rfEnd !== 'finished' && L.steps) {
          t += ' It ended in step ' + L.step + ' of ' + L.steps + (L.op ? ' (' + L.op + (L.file ? ' ' + L.file : '') + ')' : '') + '.';
          if (L.keeps != null) t += ' The fox took ' + L.keeps + ' report' + (L.keeps === 1 ? '' : 's') + ' from the page' +
            (L.keeps ? ', the last ' + (L.keepAgeMs / 1000).toFixed(1) + ' s before the end, never more than ' + (L.keepGapMs / 1000).toFixed(1) + ' s apart' : '') +
            (L.keepRefused || L.keepDenied ? '; it refused ' + ((L.keepRefused || 0) + (L.keepDenied || 0)) : '') + '.';
        }
      }
    }
  }
  d.textContent = t;
  d.className = bad ? 'error' : 'hint';
  d.hidden = !t;
  // The Audio files page: the same test, the same state, its own STOP.
  var fileCap = s.band !== '80m';
  $('fileRf').hidden = !fileCap;
  $('fileRfHint').hidden = !fileCap;
  $('fileRfFreq').textContent = s.txFreq || s.freq;
  $('fileRfStop').disabled = !running;
  $('fileRfStatus').className = st.className;
  $('fileRfStatus').textContent = st.textContent;
  var fm = $('fileRfMsg');
  fm.textContent = m.textContent + (t ? ' ' + t : '');
  fm.className = bad && !live ? 'error' : 'hint';
  fileTxButtons(fileCap && can, live && s.test === 'file' ? s.testFile : '', running);
  // Next to the editor's button: what stands in the way first, else the
  // same news as on the Test page.
  var pm = $('payRfMsg');
  pm.textContent = live || running ? m.textContent :
    !cfgLoaded ? 'The fox\'s settings have not been read yet.' :
    unsaved ? 'Save payload first: the editor has changes that are not on the fox. Nothing is transmitted, and nothing is saved by itself.' :
    empty ? 'The fox has no payload saved.' : m.textContent + (t ? ' ' + t : '');
  pm.className = unsaved && !live && !running ? 'error' : bad && !live ? 'error' : 'hint';
}

var RF_UNSURE = 'The fox did not answer this request, so this page does not know whether a test started. If one did, this page does not keep it running: it stops by itself within a few seconds, and STOP ends it now. Nothing is sent again by itself. ';
// ---- reporting in
// While this page's own test runs it reports in once a second, naming the
// test; the fox ends the test 5 s after the last report. The reports come
// from a small worker of this page, with its own clock and its own
// requests: a browser slows the timers of a page that is in the background
// or behind another window down to one a minute, and a page busy with
// something else is late too, and either would end a healthy test. The
// worker lives and dies with this page: closing or reloading the page ends
// the reports, and with them the test. It never asks for more time, and it
// reports for the one test this page started only. If the browser has no
// workers, or one cannot be started, the page's own timer reports, as
// before. A refusal is final (not this page's test any more); a report
// that gets no answer is simply followed by the next one.
// (2.0.0-rc.20) With the number of the test goes its key, which the fox told
// this page alone in its "accepted" answer. The number is in the status for
// every page to read, and keeps nothing alive without the key.
var HB_SRC = 'var t=0,run=0,key="",tok="",url="";' +
  'function beat(){var r=run,c=new AbortController(),k=setTimeout(function(){c.abort();},2500);' +
  'fetch(url,{method:"POST",cache:"no-store",headers:{"X-Fox-Token":tok,"Content-Type":"text/plain"},body:"run="+r+"&key="+key,signal:c.signal})' +
  '.then(function(x){clearTimeout(k);postMessage({run:r,status:x.status});},function(){clearTimeout(k);postMessage({run:r,status:0});});}' +
  'onmessage=function(e){clearInterval(t);t=0;if(e.data&&e.data.run){run=e.data.run;key=e.data.key;tok=e.data.token;url=e.data.url;beat();t=setInterval(beat,1000);}};';
function hbStop() {
  clearInterval(rfKeepTimer);
  rfKeepTimer = 0;
  if (hb) { try { hb.postMessage({}); hb.terminate(); } catch (e) {} hb = null; }
}
function rfReported(run, status) {
  if (!rfMine || rfMineRun !== run) return;
  if (status === 409 || status === 403) rfDisown();
  poll();
}
function hbStart(run, tok, key) {
  hbStop();
  hbLast = Date.now();
  try {
    var u = URL.createObjectURL(new Blob([HB_SRC], { type: 'text/javascript' }));
    var w = new Worker(u);
    // Only a report the fox answered counts as "reported" (2.0.0-rc.17). In
    // rc.16 any message of the worker did, also "my request failed": a
    // worker that runs but cannot reach the fox then kept the page's own
    // timer from ever taking over, nothing reached the fox, and every test
    // of more than 5 s ended as "the web page no longer reported in".
    w.onmessage = function (e) {
      if (hb !== w) return;
      if (e.data.status === 200) { hbLast = Date.now(); rfReported(e.data.run, 200); return; }
      // Not answered, or refused: the page reports itself, now. A worker
      // that is refused is not used any more (its requests are not what
      // the fox takes from this page); only a refusal of the page's own
      // report ends its ownership of the test.
      if (e.data.status) { hb = null; try { w.postMessage({}); w.terminate(); } catch (x) {} }
      rfReport();
    };
    w.onerror = function () { if (hb === w) { hb = null; } };
    w.postMessage({ run: run, key: key, token: tok, url: location.origin + '/api/test/keep' });
    hb = w;
    setTimeout(function () { URL.revokeObjectURL(u); }, 10000);
  } catch (e) { hb = null; }
  // The page's own timer stands behind the worker: when the fox has not
  // answered a report of the worker's for a while (no worker, it was
  // stopped, or its requests do not get through), the page reports itself.
  rfKeepTimer = setInterval(function () { if (!hb || Date.now() - hbLast > 1800) rfReport(); }, 1000);
}
function rfDisown() { rfMine = false; rfMineRun = 0; rfMineKey = ''; hbStop(); }
function rfOwn(run, tok, key) {
  rfMine = true;
  rfMineRun = run;
  rfMineToken = tok;
  rfMineKey = key;
  hbStart(run, tok, key);
}
function rfReport() {
  if (!rfMine) return;
  var run = rfMineRun;
  api('POST', '/api/test/keep', 'run=' + run + '&key=' + rfMineKey, false, 2500).then(function (j) { rfReported(run, j.status); }).catch(function () {});
}

// Choosing a payload asks nothing of the fox.
$('rfPay').addEventListener('change', function () { rfNote = ''; if (state) showRfTest(state); });

// Every RF test of this page starts here: one press, one request, never
// repeated. what: the kind and what goes with it, without the number.
function rfStart(what, tail) {
  var seq = rfSeq, tok = token, stops = rfStops;
  var body = what + '&rf=1&ack=antenna-v1&seq=' + seq + (tail || '');
  rfStopping = null; // a STOP still being repeated was for the test before this one
  // One press, one request: the buttons are off before it is sent.
  rfSending = true;
  rfNote = '';
  showRfTest(state);
  var after = function () { rfSending = false; poll(); };
  api('POST', '/api/test', body).then(function (j) {
    if (j.ok) {
      // STOP was pressed while this answer was on its way: that test is not
      // kept alive, and the fox, which has accepted it, is told once more.
      if (stops !== rfStops) rfStopNow();
      else rfOwn(seq, tok, j.key || '');
    } else {
      // A refusal (4xx) or nothing sent: certain. Anything else: not known.
      rfNote = j.noSession || (j.status >= 400 && j.status < 500) ? 'Not started, nothing was transmitted: ' + j.error + '. ' : RF_UNSURE;
    }
  }).catch(function () { rfNote = RF_UNSURE; }).then(after, after);
}

var rfBtns = document.querySelectorAll('[data-rftest]');
for (var r = 0; r < rfBtns.length; r++) rfBtns[r].addEventListener('click', function () {
  var kind = this.dataset.rftest;
  if (!antAck || rfSending || !state || !state.rfCap || !rfAvailable(kind)) return;
  // No time from the page: what is asked for is sent to its own end, once
  // (full=1); the fox works out its own bound.
  rfStart('kind=' + kind + '&full=1', kind === 'payload' ? '&src=' + encodeURIComponent($('rfPay').value) : '');
});
// The editor's button: the payload saved on the fox, named by the text
// this page holds as saved. Never the editor's text: with unsaved changes
// nothing is sent at all. The fox compares and refuses if it has another.
$('payRfFull').addEventListener('click', function () {
  if (!antAck || rfSending || !state || !state.rfCap || !cfgLoaded || payloadUnsaved() || !foxPayload.trim()) return;
  rfStart('kind=payload&src=stored&sum=' + textSum(foxPayload.trim()) + '&full=1');
});
// STOP. This page lets go of its test first, before the fox is asked and
// whatever becomes of that request: with no more reports the fox ends the test
// by itself (within s.rfKeep seconds), also when no STOP ever reaches it. The
// request ends it at once, so it is repeated a few times when it gets no
// answer. Nothing here or in the status makes the test this page's again.
var RF_STOP_TRIES = 3;
function rfStopNow() {
  var me = rfStopping = { tries: 0 };
  rfStops++;
  rfDisown();
  rfNote = 'STOP was pressed, and this page no longer keeps a test alive. ';
  if (state) showRfTest(state);
  (function ask() {
    me.tries++;
    api('POST', '/api/test/stop', '', false, 2500).then(function (j) { return !!j.ok; }, function () { return false; }).then(function (done) {
      if (rfStopping !== me) return; // pressed again, or another test was started since
      if (done) { rfStopping = null; rfNote = ''; }
      else if (me.tries < RF_STOP_TRIES) setTimeout(function () { if (rfStopping === me) ask(); }, 300);
      else {
        rfStopping = null;
        rfNote = 'STOP DID NOT REACH THE FOX. This page no longer keeps a test alive, so an RF test it started ends by itself within ' + ((state && state.rfKeep) || 5) + ' s. To be sure, press STOP again or unplug the fox. ';
      }
      if (state) showRfTest(state);
      poll();
    });
  })();
}
$('rfStop').addEventListener('click', rfStopNow);
$('payRfStop').addEventListener('click', rfStopNow);
$('fileRfStop').addEventListener('click', rfStopNow);
// The Transmit buttons of the Audio files page: off unless a test can be
// started now; the one of the file on the air is its Stop. Play is off
// while anything runs on the fox (it serves no files then); a Stop of what
// plays here stays usable.
function fileTxButtons(can, onAir, running) {
  var b = document.querySelectorAll('[data-filetx]'), i;
  for (i = 0; i < b.length; i++) {
    var on = !!onAir && b[i].dataset.filetx === onAir;
    b[i].textContent = on ? 'Stop transmitting' : 'Transmit';
    b[i].disabled = on ? false : !can;
    b[i].setAttribute('aria-label', (on ? 'Stop transmitting ' : 'Transmit ') + b[i].dataset.filetx + (on ? '' : ' on the radio'));
  }
  b = document.querySelectorAll('[data-pv]');
  for (i = 0; i < b.length; i++) b[i].disabled = !!running && !(pv && pv.name === b[i].dataset.pv);
  b = document.querySelectorAll('#files .danger.del, #upload');
  for (i = 0; i < b.length; i++) b[i].disabled = !!running;
}
// One press: that file, by its exact name, once, on the radio. Nothing is
// played here, and what plays here is stopped (it is not what is on the air).
function fileTransmit(name) {
  if (!antAck) { antOpen(); return; }
  if (rfSending || !state || !state.rfCap || state.band === '80m' || state.test) return;
  if (pv) pvStop('Stopped in this browser: ' + name + ' is being sent on the radio instead.');
  rfStart('kind=file&full=1&name=' + encodeURIComponent(name));
}

var sug = document.querySelectorAll('[data-suggest]');
for (var q = 0; q < sug.length; q++) sug[q].addEventListener('click', function () {
  var f = $(this.dataset.suggest);
  if (String(f.value).trim() !== '') return; // never over a text that is there
  f.value = SUGGEST[this.dataset.suggest];
  changed();
  f.focus();
});

// ---------------------------------------------------------------- files
function size(n) { return n < 1024 ? n + ' B' : n < 1048576 ? (n / 1024).toFixed(1) + ' KB' : (n / 1048576).toFixed(2) + ' MB'; }

// ---- Play: an audio file heard in this browser
// The file is read from the fox the way Download reads it (a GET of the
// file, nothing else), decoded here (preview.js) and played through this
// computer's audio output. It is not a transmission and not a test: no
// request that could start one is made from here. One file at a time;
// Play on another file, Stop, leaving this page of the site or closing it
// ends what plays, and a file still being read or decoded is given up.
var pv = null, pvSeq = 0;
function pvButtons() {
  var b = document.querySelectorAll('[data-pv]');
  for (var i = 0; i < b.length; i++) {
    var on = !!pv && pv.name === b[i].dataset.pv;
    b[i].textContent = on ? 'Stop' : 'Play';
    b[i].setAttribute('aria-label', (on ? 'Stop ' : 'Play ') + b[i].dataset.pv + ' in this browser');
  }
}
function pvSay(text, bad) { var m = $('pvMsg'); m.textContent = text; m.className = bad ? 'error' : 'hint'; }
function pvStop(text, bad) {
  var p = pv;
  pv = null;
  if (p) {
    if (p.ctl) try { p.ctl.abort(); } catch (e) {}
    if (p.src) { p.src.onended = null; try { p.src.stop(); } catch (e) {} try { p.src.disconnect(); } catch (e) {} }
    if (p.ctx) try { p.ctx.close(); } catch (e) {}
  }
  pvButtons();
  if (text != null) pvSay(text, bad);
}
function pvPlay(name) {
  pvStop(null);
  var id = ++pvSeq, me = { id: id, name: name, ctl: window.AbortController ? new AbortController() : null, ctx: null, src: null };
  var mine = function () { return !!pv && pv.id === id; };
  var no = function (why) { if (mine()) pvStop('Cannot play ' + name + ' here: ' + why + '. Nothing was transmitted.', true); };
  pv = me;
  pvButtons();
  pvSay('Reading ' + name + ' from the fox…');
  var AC = window.AudioContext || window.webkitAudioContext;
  if (!AC || !window.FoxAudio) { no('this browser cannot play audio from a page'); return; }
  // Made at the click, which is what lets a browser play sound at all.
  try { me.ctx = new AC(); } catch (e) { no('this browser did not open its audio output'); return; }
  fetch('/api/files/' + encodeURIComponent(name), { cache: 'no-store', signal: me.ctl ? me.ctl.signal : undefined }).then(function (r) {
    if (!r.ok) return r.text().then(function (t) {
      var why = 'the fox answered ' + r.status;
      try { why = JSON.parse(t).error || why; } catch (e) {}
      throw { say: why };
    });
    return r.arrayBuffer();
  }).then(function (buf) {
    if (!mine()) return null;
    pvSay('Decoding ' + name + '…');
    return FoxAudio.decode(name, new Uint8Array(buf), { gain: parseInt($('modVolume').value, 10) || 32, cancelled: function () { return !mine(); } });
  }).then(function (a) {
    if (!a || !mine()) return;
    var rate = a.rate, data = a.samples;
    // Browsers need not play below 8000 Hz: such a file is played with
    // every sample twice, at twice the rate (the same sound).
    while (rate < 8000) {
      var twice = new Float32Array(data.length * 2);
      for (var i = 0; i < data.length; i++) twice[2 * i] = twice[2 * i + 1] = data[i];
      data = twice;
      rate *= 2;
    }
    var ab = me.ctx.createBuffer(1, data.length, rate);
    ab.getChannelData(0).set(data);
    var src = me.ctx.createBufferSource(), secs = (data.length / rate).toFixed(1);
    src.buffer = ab;
    src.connect(me.ctx.destination);
    src.onended = function () { if (mine()) { me.src = null; pvStop('Played ' + name + ' to its end (' + secs + ' s), in this browser. Nothing was transmitted.'); } };
    me.src = src;
    var go = function () {
      if (!mine()) return;
      src.start();
      pvSay('Playing ' + name + ' in this browser (' + secs + ' s). Not on the air: the fox transmits nothing.');
    };
    if (me.ctx.state === 'suspended') return me.ctx.resume().then(go);
    go();
  }).catch(function (e) {
    if (!mine() || (e && (e.cancelled || e.name === 'AbortError'))) return;
    no(e && e.say ? e.say : e && e.foxAudio ? e.message : e && e.name === 'TypeError' ? 'the fox did not answer' : 'this browser could not play it (' + (e && e.message ? e.message : 'unknown') + ')');
  });
}
window.addEventListener('pagehide', function () { pvStop(null); });

function loadFiles() {
  if (!state || state.band === '80m') return;
  return api('GET', '/api/files').then(function (j) {
    var tb = $('files').tBodies[0];
    // No list (the fox serves none while a test runs): the rows stay as
    // they were, with their buttons in the state the status gives them.
    if (!j.files) { $('fsText').textContent = j.error || ''; if (!(state && state.test)) { tb.textContent = ''; fileNames = null; } return; }
    tb.textContent = '';
    fileNames = j.files.filter(function (f) { return f.audio; }).map(function (f) { return f.name; });
    if (!$('steps').contains(document.activeElement)) renderSteps();
    $('fsBar').style.width = Math.min(100, Math.round(j.used * 100 / j.total)) + '%';
    $('fsText').textContent = size(j.total - j.used) + ' free of ' + size(j.total);
    j.files.forEach(function (f) {
      if (!f.audio) return;
      var tr = el('tr');
      tr.appendChild(el('td', '', f.name));
      tr.appendChild(el('td', '', size(f.size)));
      var td = el('td'), a = el('a', 'button', 'Download'), d = el('button', 'danger', 'Delete');
      var pb = el('button', 'pv', pv && pv.name === f.name ? 'Stop' : 'Play');
      pb.type = 'button';
      pb.dataset.pv = f.name;
      pb.setAttribute('aria-label', (pv && pv.name === f.name ? 'Stop ' : 'Play ') + f.name + ' in this browser');
      pb.addEventListener('click', function () { if (pv && pv.name === f.name) pvStop('Stopped.'); else pvPlay(f.name); });
      td.appendChild(pb);
      td.appendChild(document.createTextNode(' '));
      if (state && state.rfCap) {
        var tx = el('button', 'danger tx', 'Transmit');
        tx.type = 'button';
        tx.dataset.filetx = f.name;
        tx.disabled = true;
        tx.addEventListener('click', function () {
          if (state && state.testRf && state.test === 'file' && state.testFile === f.name) rfStopNow();
          else fileTransmit(f.name);
        });
        td.appendChild(tx);
        td.appendChild(document.createTextNode(' '));
      }
      d.className = 'danger del';
      a.href = '/api/files/' + encodeURIComponent(f.name);
      a.download = f.name;
      d.addEventListener('click', function () {
        if (d.dataset.sure !== '1') { d.dataset.sure = '1'; d.textContent = 'Really delete?'; setTimeout(function () { d.dataset.sure = ''; d.textContent = 'Delete'; }, 4000); return; }
        if (pv && pv.name === f.name) pvStop('');
        api('DELETE', '/api/files/' + encodeURIComponent(f.name)).then(function (r) {
          $('upMsg').textContent = r.ok ? f.name + ' deleted.' : r.error;
          loadFiles();
          validate();
        });
      });
      td.appendChild(a);
      td.appendChild(document.createTextNode(' '));
      td.appendChild(d);
      tr.appendChild(td);
      tb.appendChild(tr);
    });
    if (state) showRfTest(state);
  });
}

$('upload').addEventListener('change', function () {
  var f = this.files[0], input = this;
  if (!f) return;
  $('upMsg').className = 'hint';
  $('upMsg').textContent = 'Sending ' + f.name + ' (' + size(f.size) + ')…';
  api('PUT', '/api/files/' + encodeURIComponent(f.name), f, true).then(function (r) {
    $('upMsg').textContent = r.ok ? f.name + ' is on the fox.' : 'Not stored: ' + r.error;
    $('upMsg').className = r.ok ? 'hint' : 'error';
    input.value = '';
    loadFiles();
    validate();
  }).catch(function () {
    $('upMsg').textContent = 'Not stored: the connection was lost. The file already on the fox, if any, is unchanged.';
    $('upMsg').className = 'error';
    input.value = '';
  });
});

// -------------------------------------------------------------- actions
$('save').addEventListener('click', function () {
  var asked = fields(), text = textOf(asked);
  saveBusy(true);
  api('POST', '/api/config?rev=' + encodeURIComponent(cfgRev), text, false, SAVE_MS).then(function (j) {
    saveBusy(false);
    if (j.saved) {
      takeSettings(j, asked);
      poll();
    } else if (j.issues) {
      if (formText() === text) applyResult(j);
      else validate(); // typed on since: the answer is about another text
    } else {
      // The form is left exactly as it is.
      $('saveMsg').textContent = 'Not saved. ' + j.error;
      $('saveMsg').className = 'error';
      if (j.noSession) $('save').disabled = true;
    }
  }).catch(function () {
    // It may have been written all the same: a second save then names an older
    // revision and is refused. Nothing typed here is lost either way.
    $('saveMsg').textContent = 'The fox did not answer, so this page does not know whether this was saved. "Discard changes" shows what the fox has now.';
    $('saveMsg').className = 'error';
    saveBusy(false);
  });
});

$('revert').addEventListener('click', function () { loadConfig(true); });

$('import').addEventListener('change', function () {
  var f = this.files[0];
  if (!f) return;
  // A browser reports nothing when the file that is still in the field is chosen
  // again. It is taken out at once, whatever becomes of it; f stays readable.
  this.value = '';
  if (f.size > 8192) { $('importMsg').textContent = f.name + ' is too large to be a config.txt.'; $('importMsg').className = 'error'; return; }
  f.text().then(function (text) {
    return api('POST', '/api/config/validate', text, false, SAVE_MS).catch(function () {
      return { error: 'Not loaded: the fox did not answer. Choose the file again.' };
    });
  }, function () {
    return { error: 'Not loaded: this browser could not read ' + f.name + '.' };
  }).then(function (j) {
    if (!j.cfg) { $('importMsg').textContent = j.error; $('importMsg').className = 'error'; return; }
    fill(j.cfg);
    dirty = true;
    $('savebar').hidden = false;
    applyResult(j);
    $('importMsg').className = j.ok ? 'hint' : 'error';
    $('importMsg').textContent = f.name + ' loaded' + (j.ok ? '. Check Setup and Payload, then save.' : ', with problems: see Setup and Payload.');
  });
});

$('setClock').addEventListener('click', function () {
  if (!epochUsable(nowEpoch())) { clockMsg('This computer\'s clock looks wrong: nothing was sent.', true); return; }
  api('POST', '/api/time', 'epoch=' + nowEpoch()).then(function (j) {
    clockMsg(j.ok ? 'Set from this computer.' : 'Not set: ' + j.error, !j.ok);
    poll();
  }).catch(function () { clockMsg('Not set: the fox did not answer.', true); });
});

function twice(btn, label, fn) {
  btn.addEventListener('click', function () {
    if (btn.dataset.sure !== '1') {
      btn.dataset.sure = '1';
      btn.textContent = 'Click again to confirm';
      setTimeout(function () { btn.dataset.sure = ''; btn.textContent = label; }, 4000);
      return;
    }
    btn.dataset.sure = '';
    btn.textContent = label;
    fn();
  });
}
twice($('restart'), 'Restart the fox', function () {
  api('POST', '/api/restart', '').then(function (r) {
    $('banner').textContent = r.ok ? 'The fox restarts. This page reconnects in about 20 seconds.' : r.error;
    $('banner').hidden = false;
    if (r.ok) state = null;
  });
});
twice($('usbdisk'), 'Give the drive SMARTFOX to the computer', function () {
  api('POST', '/api/usbdisk', '').then(function (r) { if (!r.ok) { $('banner').textContent = r.error; $('banner').hidden = false; } poll(); });
});

// ----------------------------------------------------------------- tabs
var tabs = document.querySelectorAll('#tabs button');
function show(name) {
  for (var i = 0; i < tabs.length; i++) {
    var on = tabs[i].dataset.tab === name;
    tabs[i].setAttribute('aria-selected', on ? 'true' : 'false');
    $('p-' + tabs[i].dataset.tab).hidden = !on;
  }
  if (name !== 'files' && pv) pvStop('');
  if (name === 'files') loadFiles();
  if (name === 'payload') { loadPresets(); loadFiles(); }
  if (name === 'setup') loadPresets();
  if (name === 'test') loadChoices();
}
for (var t = 0; t < tabs.length; t++) tabs[t].addEventListener('click', function () { show(this.dataset.tab); });

$('form').addEventListener('input', changed);
$('form').addEventListener('change', changed);
$('form').addEventListener('submit', function (e) { e.preventDefault(); });
$('payload').addEventListener('input', changed);
$('modeSteps').addEventListener('click', function () { mode(true); });
$('modeAdv').addEventListener('click', function () { mode(false); });
window.addEventListener('beforeunload', function (e) { if (dirty) { e.preventDefault(); e.returnValue = ''; } });

poll();
setInterval(poll, 2000);
})();
