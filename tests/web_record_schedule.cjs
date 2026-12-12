/* Scheduled recordings against the embedded console and a paced file source. */
const assert = require('node:assert/strict');
const fs = require('node:fs');
const net = require('node:net');
const path = require('node:path');
const {spawn} = require('node:child_process');
const {setTimeout: delay} = require('node:timers/promises');

(async () => {
  const executable = path.resolve(process.env.NGENE_EXECUTABLE || 'build/ngene');
  const root = fs.mkdtempSync(path.resolve('build/record-schedule-test-'));
  const input = path.join(root, 'input.cs8');
  const profile = path.join(root, 'input.ini');
  const captures = path.join(root, 'captures');
  fs.mkdirSync(captures);
  fs.writeFileSync(input, Buffer.alloc(4800000));
  const ini = fs.readFileSync('config/replay.ini', 'utf8')
    .replace('16000000', '2400000').replace('16000', '2400')
    .replace('loop=false', 'loop=true').replace('path=', 'path=' + input)
    .replace('prefix=replay_capture', 'prefix=scheduled\ndirectory=' + captures);
  fs.writeFileSync(profile, ini);
  const listener = net.createServer();
  await new Promise(resolve => listener.listen(0, '127.0.0.1', resolve));
  const {port} = listener.address();
  await new Promise(resolve => listener.close(resolve));
  const base = 'http://127.0.0.1:' + port;
  let child, exited, browser, token;
  async function request(route, body, expected = 200) {
    const options = {signal: AbortSignal.timeout(2000)};
    if (body !== undefined) Object.assign(options, {method: 'POST',
      headers: {'Content-Type':'application/json', 'X-NGene-Token':token},
      body: JSON.stringify(body)});
    const response = await fetch(base + '/api/v1/' + route, options);
    const data = await response.json();
    assert.equal(response.status, expected, JSON.stringify(data));
    return data;
  }
  async function start() {
    child = spawn(executable, ['--web', '--port', String(port), '--config', profile,
      '--output-dir', root], {stdio:'ignore', windowsHide:true});
    exited = new Promise((resolve, reject) => {
      child.once('close', resolve);
      child.once('error', reject);
    });
    for (let attempt=0; attempt<100 && child.exitCode === null; ++attempt) {
      try { token = (await request('bootstrap')).token; return; }
      catch { await delay(50); }
    }
    throw Error('Receiver bootstrap unavailable');
  }
  async function stop() {
    await request('shutdown', {}, 202);
    await exited;
  }
  const route = 'recording/schedule';
  try {
    await start();
    const now = Math.floor(Date.now()/1000);
    const startFirst = now + 9;
    const one = await request(route, {start_unix:startFirst, end_unix:startFirst+3});
    assert.equal(one.entries.length, 1);
    const two = await request(route, {start_unix:startFirst+4, end_unix:startFirst+7});
    assert.equal(two.entries.length, 2);
    await request(route, {start_unix:startFirst+2, end_unix:startFirst+5}, 409);
    await request(route, {start_unix:startFirst, end_unix:startFirst}, 400);
    const removable = await request(route, {start_unix:startFirst+30, end_unix:startFirst+34});
    await request(route+'/remove', {id:removable.entries[2].id});
    await stop();
    await start();
    const restored = await request(route);
    assert.deepEqual(restored.entries.map(x=>x.id), two.entries.map(x=>x.id));
    const deadline = Date.now()+25000;
    let state;
    do {
      state = await request(route);
      if (state.entries.every(x=>x.state==='completed')) break;
      assert(!state.entries.some(x=>['missed','failed','interrupted'].includes(x.state)), JSON.stringify(state));
      await delay(100);
    } while (Date.now()<deadline);
    assert.deepEqual(state.entries.map(x=>x.state), ['completed','completed']);
    const recorded = fs.readdirSync(captures).filter(name=>name.endsWith('.cs8'));
    assert.equal(recorded.length, 2);
    assert(recorded.every(name=>fs.statSync(path.join(captures,name)).size>0));
    if (process.env.PLAYWRIGHT_MODULE) {
      const {chromium} = require(process.env.PLAYWRIGHT_MODULE);
      browser = await chromium.launch({executablePath:process.env.BROWSER_EXECUTABLE});
      const page = await browser.newPage();
      await page.goto(base);
      await page.locator('[data-view="record"]').click();
      const actionRows = await page.locator('#recordingView .workspace-hero .workspace-actions button')
        .evaluateAll(buttons => buttons.map(button => button.getBoundingClientRect().top));
      assert.equal(actionRows.length, 4);
      assert.equal(new Set(actionRows).size, 1, 'Recording actions share a row');
      await page.getByRole('button',{name:'Schedule a recording'}).click();
      assert(await page.locator('#scheduleStart').evaluate(input=>document.activeElement===input));
      await page.getByText('Completed', {exact:true}).first().waitFor();
      const fillLocal = (id, value) => page.locator(id).evaluate((element, minutes) => {
        const date = new Date(Date.now()+minutes*60000);
        const local = new Date(date.getTime()-date.getTimezoneOffset()*60000);
        element.value=local.toISOString().slice(0,16);
      }, value);
      await fillLocal('#scheduleStart', 10);
      await page.locator('#scheduleDuration').fill('2');
      await page.locator('#scheduleAdd').click();
      await page.getByText('Scheduled', {exact:true}).waitFor();
      await page.locator('#scheduleMode').selectOption('end');
      await fillLocal('#scheduleStart', 20);
      await fillLocal('#scheduleEnd', 23);
      await page.locator('#scheduleAdd').click();
      await page.locator('#recordScheduleEntries tr').nth(3).waitFor();
      const pending=(await request(route)).entries.filter(x=>x.state==='waiting');
      assert.deepEqual(pending.map(x=>x.end_unix-x.start_unix), [120,180]);
      await page.getByRole('button',{name:'Cancel',exact:true}).first().click();
      await page.locator('#recordScheduleEntries tr').nth(3).waitFor({state:'detached'});
    }
    await stop();
    console.log('PASS: recording schedule, append, overlap rejection, persistence, execution and removal');
  } finally {
    if (browser) await browser.close();
    if (child && child.exitCode === null) child.kill();
  }
})().catch(error=>{console.error(error);process.exitCode=1;});
