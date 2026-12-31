// The page's keep-alive during an RF test, on the real page against the
// simulator (which runs the real RF policy on real time: a test nobody
// reports in for ends after RF_TEST_KEEPALIVE_MS).
//   FOXSIM_ID_MS=3000 FOXSIM_WPM=2 foxsim 2m <A>      NODE_PATH=... node test/host/browser_keepalive.js <A>
// FOXSIM_ID_MS=3000: the simulator's callsign test ends by itself after 3 s.
// FOXSIM_WPM=2: the CW messages take long enough to lose the page in the
// middle of one (since 2.0.0-rc.16 a test has no time from the page: it
// ends when what it sends is through).
// Responses are delayed, repeated and reordered here the way a network may:
// two requests on two connections have no order.
const { chromium } = require('playwright-core');
const assert = require('assert');

(async () => {
  const [pa] = process.argv.slice(2);
  const base = `http://127.0.0.1:${pa}`;
  const browser = await chromium.launch({ executablePath: process.env.CHROME || '/usr/bin/chromium', headless: true });
  let n = 0;
  // BASELINE=1: go on after a failed check and list them (to show what an
  // older page fails).
  let red = 0;
  const ok = (cond, what) => {
    n++;
    if (!cond && process.env.BASELINE) { red++; console.log('RED  ' + what); return; }
    assert.ok(cond, what);
    console.log('ok   ' + what);
  };
  const sleep = ms => new Promise(r => setTimeout(r, ms));
  const errs = [];

  const open = async busy => {
    const ctx = await browser.newContext({ viewport: { width: 1100, height: 1000 } });
    const page = await ctx.newPage();
    page.on('pageerror', e => errs.push('pageerror ' + e.message));
    const sent = [];
    page.on('request', r => { if (r.method() !== 'GET') sent.push(new URL(r.url()).pathname + ' ' + (r.postData() || '')); });
    await page.goto(base + '/');
    await page.waitForFunction(() => !document.getElementById('antModal').hidden);
    await page.click('#antOk');
    await page.click('[data-tab=test]');
    if (!busy) await page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length === 5, null, { timeout: 15000 });
    else await page.waitForFunction(() => !document.getElementById('rfStop').disabled, null, { timeout: 15000 });
    return { ctx, page, sent, keeps: () => sent.filter(p => p.startsWith('/api/test/keep')).length };
  };
  // the fox's own word, not through the page
  const fox = async ctx => (await ctx.request.get(base + '/api/state')).json();
  const idle = async ctx => {
    for (let i = 0; i < 100; i++) {
      if (!(await fox(ctx)).rfOn) return;
      await sleep(100);
    }
    throw new Error('still on');
  };

  const start = async (page, kind) => {
    const accepted = page.waitForResponse(r => r.url().endsWith('/api/test') && r.status() === 200);
    await page.click('[data-rftest=' + kind + ']');
    await accepted;
  };
  // One status request of the page, answered by the fox now and handed to
  // the page later: what a slow connection does.
  const holdOne = async page => {
    const h = { on: true, held: null };
    await page.route('**/api/state', async route => {
      if (!h.on || h.held) return route.continue();
      const resp = await route.fetch();
      h.held = { route, resp, body: await resp.text() };
    });
    for (let i = 0; i < 60 && !h.held; i++) await sleep(100);
    h.on = false;
    h.deliver = () => h.held.route.fulfill({ response: h.held.resp, body: h.held.body });
    return h;
  };

  // ---- 1. a status sampled before the test was accepted, delivered after: a long message
  {
    const { ctx, page, keeps } = await open();
    const h = await holdOne(page);
    ok(h.held && JSON.parse(h.held.body).testRf === false, 'a status request of the page is on its way: sampled idle, not yet delivered');
    await start(page, 'cwmsg2', 30);
    await sleep(300);
    ok((await fox(ctx)).rfOn === true, 'message 2 was accepted and runs');
    await h.deliver(); // the old answer arrives now
    await sleep(7000); // longer than the keep-alive time
    const st = await fox(ctx);
    ok(st.rfOn === true && st.rfEnd === 'running' && st.test === 'cwmsg2', 'after 7 s it still runs: the late idle answer did not stop the page reporting in (' + st.rfEnd + ')');
    ok(keeps() >= 5, 'the page kept reporting in (' + keeps() + ' times)');
    ok((await page.textContent('#rfMsg')).startsWith('Started from this page'), 'and still calls the test its own');
    if (await page.isEnabled('#rfStop')) await page.click('#rfStop');
    await idle(ctx);
    ok((await fox(ctx)).rfEnd === 'stopped', 'STOP still ends it');
    const k = keeps();
    await sleep(2500);
    ok(keeps() <= k + 1, 'after STOP the page no longer reports in');
    await ctx.close();
  }

  // ---- 2. the same late answer and the callsign: over before the keep-alive time, so it was never noticed
  {
    const { ctx, page } = await open();
    const h = await holdOne(page);
    await start(page, 'id', 30);
    await sleep(300);
    await h.deliver();
    await sleep(4500);
    const st = await fox(ctx);
    ok(st.rfOn === false && st.rfEnd === 'finished', 'a callsign (3 s here) finishes whether the page reports in or not (' + st.rfEnd + ')');
    await ctx.close();
  }

  // ---- 3. an old answer during the test: repeated, out of order
  {
    const { ctx, page } = await open();
    const before = await (await ctx.request.get(base + '/api/state')).text(); // idle, before the test
    await start(page, 'cwmsg1', 30);
    await sleep(1500);
    let n = 0;
    await page.route('**/api/state', async route => {
      if (n++ >= 2) return route.continue();
      const resp = await route.fetch();
      await route.fulfill({ response: resp, body: before }); // twice: the answer from before the test
    });
    await sleep(7000);
    const st = await fox(ctx);
    ok(n >= 2 && st.rfOn === true && st.test === 'cwmsg1', 'answers from before the test, delivered twice during it, do not end it (' + st.rfEnd + ')');
    if (await page.isEnabled('#rfStop')) await page.click('#rfStop');
    await idle(ctx);
    await ctx.close();
  }

  // ---- 4. the page is gone: the fox ends the test by itself, in the same time as before
  {
    const { ctx, page } = await open();
    const other = await browser.newContext();
    await start(page, 'cwmsg3', 60);
    await sleep(2500);
    ok((await fox(other)).rfOn === true, 'a test runs');
    await ctx.close();
    const t0 = Date.now();
    let st;
    for (;;) { st = await fox(other); if (!st.rfOn || Date.now() - t0 > 9000) break; await sleep(200); }
    const took = Date.now() - t0;
    ok(st.rfOn === false && st.rfEnd === 'stopped: the web page no longer reported in' && took > 3500 && took < 6500, 'page closed: the fox stops within the keep-alive time (' + took + ' ms after the page went)');
    await other.close();
  }

  // ---- 5. the tab is reloaded: the new page does not own the test, and does not keep it
  {
    const { ctx, page, keeps } = await open();
    await start(page, 'cwmsg1', 60);
    await sleep(1500);
    const k = keeps();
    await page.reload();
    await page.click('[data-tab=test]');
    await page.waitForFunction(() => document.getElementById('rfMsg').textContent.includes('not started from this page'), null, { timeout: 5000 });
    const t0 = Date.now();
    let st;
    for (;;) { st = await fox(ctx); if (!st.rfOn || Date.now() - t0 > 9000) break; await sleep(200); }
    ok(st.rfEnd === 'stopped: the web page no longer reported in' && keeps() === k, 'reloaded: nothing reports in for the test any more and it ends (' + (Date.now() - t0) + ' ms)');
    await ctx.close();
  }

  // ---- 6. an old page does not keep another page's test alive
  {
    const A = await open();
    await start(A.page, 'cwmsg1', 60);
    await sleep(1200);
    // A no longer gets a status (a stalled connection); what it sends still arrives
    await A.page.route('**/api/state', route => route.abort());
    const B = await open(true);
    await B.page.click('#rfStop');
    await idle(B.ctx);
    await B.page.waitForFunction(() => document.querySelectorAll('[data-rftest]:not([disabled])').length === 5, null, { timeout: 8000 });
    await start(B.page, 'cwmsg3', 60);
    await sleep(500);
    const other = await browser.newContext();
    ok((await fox(other)).test === 'cwmsg3', 'a second page stopped the first page\'s test and started its own');
    await B.ctx.close(); // and goes away
    const t0 = Date.now();
    let st;
    for (;;) { st = await fox(other); if (!st.rfOn || Date.now() - t0 > 9000) break; await sleep(200); }
    ok(st.rfOn === false && st.rfEnd === 'stopped: the web page no longer reported in', 'the first page, still reporting in for its own test, does not keep the other one alive (' + st.rfEnd + ' after ' + (Date.now() - t0) + ' ms)');
    const k = A.keeps();
    await sleep(2500);
    ok(A.keeps() <= k + 1, 'and it has stopped reporting in');
    await A.ctx.close();
    await other.close();
  }

  // ---- 7. a test ends when what it sends is through, with the page reporting in all the while
  {
    const { ctx, page, keeps } = await open();
    await start(page, 'id');
    await sleep(4500);
    const st = await fox(ctx);
    ok(st.rfOn === false && st.rfEnd === 'finished', 'reporting in never extends a test beyond its end (' + st.rfEnd + ')');
    const k = keeps();
    await sleep(2500);
    ok(keeps() <= k + 1, 'and the page stops reporting in when the test is over');
    await ctx.close();
  }

  // ---- 8. reports that do not arrive
  {
    const { ctx, page } = await open();
    let drop = 3;
    await page.route('**/api/test/keep', route => (drop-- > 0 ? route.abort() : route.continue()));
    await start(page, 'cwmsg2', 30);
    await sleep(7000);
    ok((await fox(ctx)).rfOn === true, 'three reports in a row lost: the next ones keep the test');
    await page.unroute('**/api/test/keep');
    await page.route('**/api/test/keep', route => route.abort());
    const t0 = Date.now();
    let st;
    for (;;) { st = await fox(ctx); if (!st.rfOn || Date.now() - t0 > 9000) break; await sleep(200); }
    ok(st.rfEnd === 'stopped: the web page no longer reported in' && Date.now() - t0 < 6500, 'none arrive any more: the fox stops within the keep-alive time');
    await page.waitForFunction(() => document.getElementById('rfStatus').textContent === 'TX off', null, { timeout: 5000 });
    ok(/no longer reported in/.test(await page.textContent('#rfBox')), 'and the page says why it ended');
    await ctx.close();
  }

  // ---- 9. the fox accepts the test and its answer never reaches the page:
  // the page does not take the test for its own (a status cannot tell whose
  // it is), so the fox stops it on the keep-alive time; said on the page
  {
    const { ctx, page, keeps, sent } = await open();
    await page.route('**/api/test', async route => { await route.fetch(); await route.abort(); });
    await page.click('[data-rftest=cwmsg1]');
    const t0 = Date.now();
    await sleep(600);
    ok((await fox(ctx)).test === 'cwmsg1', 'accepted by the fox, the answer lost: the test runs');
    await page.waitForFunction(() => /did not answer this request/.test(document.getElementById('rfMsg').textContent), null, { timeout: 4000 });
    ok(/does not know whether a test started.*stops by itself.*STOP ends it now.*Nothing is sent again by itself.*not started from this page/.test(await page.textContent('#rfMsg')) &&
      (await page.isEnabled('#rfStop')), 'the page says it does not know, that such a test stops by itself, and offers STOP');
    let st;
    for (;;) { st = await fox(ctx); if (!st.rfOn || Date.now() - t0 > 9000) break; await sleep(200); }
    ok(st.rfOn === false && st.rfEnd === 'stopped: the web page no longer reported in' && Date.now() - t0 < 6500, 'the fox stops it on the keep-alive time (' + (Date.now() - t0) + ' ms after the press)');
    await sleep(1500);
    ok(keeps() === 0 && sent.filter(p => p.startsWith('/api/test ')).length === 1, 'the page never reported in for it and sent its request once');
    ok(/did not answer this request.*Last RF test: stopped: the web page no longer reported in/.test(await page.textContent('#rfMsg')), 'afterwards it still says so, with how the test ended');
    await ctx.close();
  }
  // ... and STOP from that page ends such a test at once
  {
    const { ctx, page } = await open();
    await page.route('**/api/test', async route => { await route.fetch(); await route.abort(); });
    await page.click('[data-rftest=cwmsg1]');
    await page.waitForFunction(() => !document.getElementById('rfStop').disabled, null, { timeout: 4000 });
    await page.click('#rfStop');
    await idle(ctx);
    ok((await fox(ctx)).rfEnd === 'stopped', 'STOP from the page that got no answer ends the test');
    await ctx.close();
  }
  // an answer that cannot be read is no acceptance either
  {
    const { ctx, page, keeps } = await open();
    await page.route('**/api/test', async route => { const resp = await route.fetch(); await route.fulfill({ response: resp, body: '<html>' }); });
    await page.click('[data-rftest=cwmsg1]');
    await page.waitForFunction(() => /did not answer this request/.test(document.getElementById('rfMsg').textContent), null, { timeout: 4000 });
    const t0 = Date.now();
    let st;
    for (;;) { st = await fox(ctx); if (!st.rfOn || Date.now() - t0 > 9000) break; await sleep(200); }
    ok(st.rfEnd === 'stopped: the web page no longer reported in' && keeps() === 0, 'an unreadable answer: not owned, stops by itself');
    await ctx.close();
  }

  // ---- 10. two pages press with the same number: the one that was refused never owns the other's test
  for (const lost of [false, true]) {
    const A = await open();
    const B = await open();
    // A hears nothing from the fox for a moment (its status stays "idle", with the same number B has)
    let stall = true;
    await A.page.route('**/api/state', route => (stall ? route.abort() : route.continue()));
    await sleep(300);
    await start(B.page, 'cwmsg2', 60);
    // A presses too; the fox refuses (the number is used up); that answer is late, or never comes
    let answer = null;
    await A.page.route('**/api/test', async route => {
      const resp = await route.fetch();
      answer = { route, resp, status: resp.status() };
    });
    await A.page.click('[data-rftest=cwmsg1]');
    for (let i = 0; i < 50 && !answer; i++) await sleep(100);
    ok(answer && answer.status === 409, 'two pages, one number: the fox accepts one and refuses the other (' + (answer && answer.status) + ')');
    stall = false; // A now sees the status: a test runs, under the number A asked with
    await sleep(2500);
    if (lost) await answer.route.abort(); else await answer.route.fulfill({ response: answer.resp });
    await sleep(1500);
    const other = await browser.newContext();
    ok((await fox(other)).test === 'cwmsg2', 'the accepted test runs');
    await B.ctx.close(); // its owner goes
    const t0 = Date.now();
    let st;
    for (;;) { st = await fox(other); if (!st.rfOn || Date.now() - t0 > 9000) break; await sleep(200); }
    ok(st.rfOn === false && st.rfEnd === 'stopped: the web page no longer reported in' && Date.now() - t0 < 6500,
      'the refused page (answer ' + (lost ? 'lost' : 'late') + ') does not keep it alive: ' + st.rfEnd + ' after ' + (Date.now() - t0) + ' ms');
    ok(A.keeps() === 0, 'and never reported in (' + A.keeps() + ' reports)');
    if (st.rfOn) { await A.page.click('#rfStop').catch(() => {}); await idle(other); }
    await A.ctx.close();
    await other.close();
  }

  ok(errs.length === 0, 'no script errors: ' + errs.join(' | '));
  await browser.close();
  console.log(red ? red + ' of ' + n + ' keep-alive browser checks failed' : n + ' keep-alive browser checks passed');
})().catch(e => { console.error('FAIL ' + e.message); process.exit(1); });
