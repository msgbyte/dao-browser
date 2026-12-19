// Run after npm run rebuild: node scripts/checks/agent-spaces.mjs
// Drives a real Dao Debug build through the dao-browser CLI in an isolated,
// headless profile: background-space approval with "Always allow", a space
// created by `call`, a multi-step `run` script, manual takeover, planned
// help, hand-back, and finish. --test-type keeps skills out of the real home.
import {strict as assert} from 'node:assert';
import {spawn} from 'node:child_process';
import {mkdir, mkdtemp, readFile, realpath, rm, writeFile} from 'node:fs/promises';
import {createServer} from 'node:http';
import {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';

const binary = resolve(process.argv[2] ??
    'engine/src/out/dao-debug/Dao Debug.app/Contents/MacOS/Dao Debug');
const cli = resolve(dirname(binary), '../Helpers/dao-browser');
const profile = await realpath(await mkdtemp(join(tmpdir(), 'dao-spaces-check-')));
const sockets = [];
let child, stderr = '';

const server = createServer((req, res) => {
  res.setHeader('Content-Type', 'text/html; charset=utf-8');
  const color = {'/second': 'blue', '/landing': 'purple'}[req.url] ?? 'red';
  res.end(`<!doctype html><title>Space check</title>
    <style>html { background: ${color} }</style>
    <button onclick="document.body.dataset.clicked = 'yes'">Press me</button>`);
});
await new Promise(resolveListen => server.listen(0, '127.0.0.1', resolveListen));
const origin = `http://127.0.0.1:${server.address().port}`;

async function until(fn, label, attempts = 300) {
  for (let i = 0; i < attempts; i++) {
    const result = await fn();
    if (result) return result;
    if (child?.exitCode != null || child?.signalCode != null) {
      throw new Error(`Browser exited: ${stderr.slice(-2000)}`);
    }
    await delay(100);
  }
  throw new Error(`Timed out: ${label}\n${stderr.slice(-2000)}`);
}

async function connect(url) {
  const socket = new WebSocket(url); sockets.push(socket);
  await new Promise((ok, fail) => { socket.onopen = ok; socket.onerror = fail; });
  let sequence = 0; const pending = new Map();
  socket.onmessage = event => {
    const msg = JSON.parse(event.data); const handler = pending.get(msg.id);
    if (!handler) return;
    pending.delete(msg.id);
    msg.error ? handler.reject(new Error(JSON.stringify(msg.error))) : handler.resolve(msg.result);
  };
  return (method, params = {}) => new Promise((ok, fail) => {
    const id = ++sequence; pending.set(id, {resolve: ok, reject: fail});
    socket.send(JSON.stringify({id, method, params}));
  });
}

async function evaluate(send, expression) {
  const result = await send('Runtime.evaluate', {expression, awaitPromise: true, returnByValue: true});
  if (result.exceptionDetails) throw new Error(JSON.stringify(result.exceptionDetails));
  return result.result.value;
}

// CPU and memory of every Dao process, sampled over `ms`.
async function sampleUsage(ms) {
  const read = async () => {
    const ps = spawn('ps', ['-A', '-o', 'pid=,ppid=,time=,rss=']);
    let out = '';
    ps.stdout.on('data', chunk => { out += chunk; });
    await new Promise(ok => ps.on('exit', ok));
    const rows = out.trim().split('\n').map(line => line.trim().split(/\s+/));
    const children = new Map();
    for (const [pid, ppid] of rows) {
      children.set(ppid, [...(children.get(ppid) ?? []), pid]);
    }
    const tree = new Set([String(child.pid)]);
    for (const pid of tree) (children.get(pid) ?? []).forEach(c => tree.add(c));
    const seconds = time => time.split(':').reduce((sum, part) => sum * 60 + Number(part), 0);
    let cpu = 0, rss = 0;
    for (const [pid, , time, kb] of rows) {
      if (tree.has(pid)) { cpu += seconds(time); rss += Number(kb); }
    }
    return {cpu, rss};
  };
  const start = await read();
  await delay(ms);
  const end = await read();
  return {cpuPercent: (end.cpu - start.cpu) / (ms / 1000) * 100, rssMb: end.rss / 1024};
}

function runCli(args, input = '') {
  const proc = spawn(cli, [...args, `--user-data-dir=${profile}`, '--no-launch',
    '--client=Dao spaces check'], {stdio: ['pipe', 'pipe', 'pipe']});
  let out = '', err = '';
  proc.stdout.on('data', chunk => { out += chunk; });
  proc.stderr.on('data', chunk => { err += chunk; });
  proc.stdin.end(input);
  return new Promise(ok => proc.on('exit', code => ok({code, out, err})));
}

// Clicks "Always allow" and then Allow in the native approval dialog.
async function approveAlways(finished = () => null) {
  const uiPort = (await readFile(join(profile, 'UIDevToolsActivePort'), 'utf8')).trim();
  const flatten = node => [node, ...(node.children ?? []).flatMap(flatten)];
  // UI DevTools snapshots widgets per connection, so reconnect until the
  // dialog exists, then keep using that connection.
  let native;
  const nodes = async () => flatten((await native('DOM.getDocument')).root);
  const click = nodeId => Promise.all(['mousePressed', 'mouseReleased'].map(type =>
    native('DOM.dispatchMouseEvent', {nodeId,
      event: {type, x: 8, y: 8, button: 'left', wheelDirection: 'none'}})));
  const checkbox = await until(async () => {
    if (finished()) {
      throw new Error(`The request ended before approval: ${JSON.stringify(finished())}`);
    }
    // The UI DevTools server takes one client at a time.
    if (native) sockets.pop()?.close();
    await delay(400);
    try {
      native = await connect(`ws://127.0.0.1:${uiPort}/0`);
    } catch {
      native = null;
      return false;
    }
    return (await nodes()).find(node => (node.attributes ?? []).includes('Checkbox'));
  }, 'Always allow checkbox', 60);
  // The dialog's input protector ignores clicks right after it opens.
  await delay(1000);
  await click(checkbox.nodeId);
  const allow = await until(async () => {
    for (const node of (await nodes()).filter(node =>
      (node.attributes ?? []).includes('DaoSystemDialogButton'))) {
      const styles = await native('CSS.getMatchedStylesForNode', {nodeId: node.nodeId});
      const properties = (styles.matchedCSSRules ?? []).flatMap(match => match.rule.style.cssProperties);
      if (properties.some(p => p.name === 'Style' && p.value === 'kProminent')) return node;
    }
    return false;
  }, 'Allow button');
  await click(allow.nodeId);
}

try {
  await mkdir(profile, {recursive: true});
  await writeFile(join(profile, 'Local State'),
                  JSON.stringify({dao: {mcp_server_enabled: true}}));
  child = spawn(binary, ['--headless', `--user-data-dir=${profile}`, '--remote-debugging-port=0',
    '--no-first-run', '--no-default-browser-check', '--use-mock-keychain', '--test-type',
    '--disable-background-networking', '--enable-ui-devtools=0',
    '--enable-features=ui-debug-tools-enable-synthetic-events'], {stdio: ['ignore', 'ignore', 'pipe']});
  child.stderr.on('data', chunk => { stderr = (stderr + chunk).slice(-10000); });
  const port = await until(async () => {
    try { return (await readFile(join(profile, 'DevToolsActivePort'), 'utf8')).split('\n')[0]; } catch { return null; }
  }, 'DevTools port');
  await until(async () => {
    try { await readFile(join(profile, 'MCP', 'runtime.json')); return true; } catch { return false; }
  }, 'MCP runtime');

  const status = await runCli(['status']);
  assert.equal(status.code, 0, status.err);
  const skill = await runCli(['skill']);
  assert.match(skill.out, /<!-- dao-browser guide [\d.]+ -->/);
  assert.match(skill.out, /<!-- end of dao-browser guide [\d.]+ -->/);
  console.log('PASS status and versioned skill guide');

  // Let startup work settle before measuring the idle baseline.
  await delay(15000);
  const idle = await sampleUsage(10000);
  const targets = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
  const pagesBefore = targets.filter(target => target.type === 'page' && target.url.startsWith('http')).length;
  const sidebar = targets.find(target => target.url === 'dao://sidebar/');
  assert.ok(sidebar, 'sidebar WebUI target');
  const sidebarSend = await connect(sidebar.webSocketDebuggerUrl);
  const created = runCli(['call', 'create_space',
    JSON.stringify({name: 'Spaces check', url: `${origin}/`})]);
  let createdEarly = null;
  created.then(result => { createdEarly = result; });
  await approveAlways(() => createdEarly);
  const createdResult = await created;
  assert.equal(createdResult.code, 0, createdResult.err);
  const spaceId = JSON.parse(createdResult.out).data.space_id;
  assert.ok(spaceId);
  const pagesAfter = (await (await fetch(`http://127.0.0.1:${port}/json/list`)).json())
      .filter(target => target.type === 'page' && target.url.startsWith(origin)).length;
  assert.equal(pagesAfter, pagesBefore + 1);
  console.log('PASS background-space approval and create_space');
  await delay(5000);
  const withSpace = await sampleUsage(10000);
  // RSS is summed per process, so shared pages count more than once.
  console.log(`INFO baseline without spaces: ${idle.cpuPercent.toFixed(1)}% CPU, ` +
              `${idle.rssMb.toFixed(0)} MB summed RSS; with one idle space: ` +
              `${withSpace.cpuPercent.toFixed(1)}% CPU, ` +
              `${withSpace.rssMb.toFixed(0)} MB summed RSS`);

  // A new connection must not prompt again for the remembered client.
  const script = await runCli(['run', '--space', spaceId], `
    await space.status('Pressing the button');
    const result = await space.waitFor({role: 'button', name: 'Press me'});
    await space.click(result.matches[0], {label: 'Press the button'});
    console.log('clicked');
    return await space.eval('document.body.dataset.clicked');`);
  assert.equal(script.code, 0, script.err);
  assert.match(script.out, /clicked/);
  assert.match(script.out, /"yes"/);
  console.log('PASS remembered client runs a multi-step script without another prompt');

  const savedPath = join(profile, 'saved', 'result.json');
  const saved = await runCli(['run', '--space', spaceId], `
    dao.saveFile(${JSON.stringify(savedPath)}, {title: (await space.info()).title});
    return 'saved';`);
  assert.equal(saved.code, 0, saved.err);
  assert.match(saved.out, /\[dao-browser\] saved /);
  assert.equal(JSON.parse(await readFile(savedPath, 'utf8')).title, 'Space check');
  const skills = await runCli(['run'],
      `return await dao.siteSkills(${JSON.stringify(origin)});`);
  assert.equal(skills.code, 0, skills.err);
  assert.ok(Array.isArray(JSON.parse(skills.out)));
  console.log('PASS the CLI saves script files locally and lists site skills');

  const action = name => evaluate(sidebarSend,
      `chrome.send('agentSpaceAction', ${JSON.stringify([name, spaceId])})`);
  const tasks = "document.querySelector('dao-sidebar-app').shadowRoot.querySelector('dao-agent-spaces').shadowRoot";
  async function expectPageColor(red, blue) {
    await until(() => evaluate(sidebarSend, `(() => {
      const image = ${tasks}.querySelector('.frame img');
      if (!image?.naturalWidth) return false;
      const ctx = document.createElement('canvas').getContext('2d');
      ctx.drawImage(image, image.naturalWidth / 2, image.naturalHeight / 2, 1, 1, 0, 0, 1, 1);
      const pixel = ctx.getImageData(0, 0, 1, 1).data;
      return Math.abs(pixel[0] - ${red}) < 10 && Math.abs(pixel[2] - ${blue}) < 10;
    })()`), `preview pixel with red=${red} and blue=${blue}`);
  }
  await evaluate(sidebarSend, `${tasks}.querySelector('.row').click()`);
  await expectPageColor(255, 0);
  const moved = await runCli(['call', 'move_cursor',
    JSON.stringify({space_id: spaceId, x: 120, y: 80})]);
  assert.equal(moved.code, 0, moved.err);
  const hasPointer = () => evaluate(sidebarSend, `!!${tasks}.querySelector('.pointer')`);
  await until(hasPointer, 'agent pointer on the first page');
  const secondTab = await runCli(['call', 'open_tab',
    JSON.stringify({space_id: spaceId, url: `${origin}/second`})]);
  assert.equal(secondTab.code, 0, secondTab.err);
  await expectPageColor(0, 255);
  assert.equal(await hasPointer(), false, 'previous page pointer on the second page');
  async function waitForSpace(predicate, label) {
    return until(async () => {
      const result = await runCli(['call', 'list_spaces']);
      assert.equal(result.code, 0, result.err);
      const space = JSON.parse(result.out).data.spaces.find(s => s.space_id === spaceId);
      return space && predicate(space) ? space : null;
    }, label);
  }

  const partialPath = join(profile, 'partial.txt');
  const interrupted = runCli(['run', '--space', spaceId], `
    console.log('partial output');
    dao.saveFile(${JSON.stringify(partialPath)}, 'partial file');
    const waiting = space.waitFor({role: 'button', name: 'Absent'}, {timeoutMs: 30000});
    await space.status('Waiting for takeover');
    await waiting;
    return 'unexpected result';`);
  await waitForSpace(s => s.status === 'Waiting for takeover', 'script started');
  await action('take_over');
  await waitForSpace(s => s.state === 'user_in_control' && s.window_visible,
      'user has control of the visible task window');
  await expectPageColor(255, 0);
  await evaluate(sidebarSend, `${tasks}.querySelector('.card-buttons .btn').click()`);
  const resumed = await interrupted;
  assert.equal(resumed.code, 0, resumed.err);
  await waitForSpace(s => s.state === 'running' && s.window_visible === false,
      'hand-back hides the task window and returns control to the AI');
  const handoff = JSON.parse(resumed.out);
  assert.equal(handoff.interrupted, true);
  assert.equal(handoff.success, false);
  assert.equal(handoff.space_id, spaceId);
  assert.ok(handoff.user_changes.active_tab_id);
  assert.doesNotMatch(resumed.out, /partial output|unexpected result/);
  await assert.rejects(readFile(partialPath), {code: 'ENOENT'});
  console.log('PASS hand-back returns the interruption to the original CLI without partial output');

  await expectPageColor(0, 255);
  console.log('PASS live preview follows the agent tab and the selected tab during takeover');

  const pages = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
  const watched = pages.find(target => target.url === `${origin}/second`);
  assert.ok(watched, 'second task tab');
  const watchedSend = await connect(watched.webSocketDebuggerUrl);
  const landingUrl = `http://localhost:${server.address().port}/landing`;
  const navigation = await watchedSend('Page.navigate', {url: landingUrl});
  assert.equal(navigation.errorText, undefined);
  await expectPageColor(128, 128);
  console.log('PASS live preview follows a cross-site navigation without reopening the panel');
  await evaluate(sidebarSend, `${tasks}.querySelector('.row').click()`);

  const help = runCli(['run', '--space', spaceId, '--timeout', '3'], `
    await space.help('Choose the delivery address');
    return (await space.info()).title;`);
  await waitForSpace(s => s.handoff_message === 'Choose the delivery address', 'help requested');
  await action('show');
  const shown = await waitForSpace(s => s.window_visible, 'task window opened for help');
  assert.equal(shown.tabs.find(tab => tab.active)?.url, landingUrl);
  console.log('PASS a help request shows the page the agent was working on in the background');
  await delay(3500);
  await action('hand_back');
  const continued = await help;
  assert.equal(continued.code, 0, continued.err);
  assert.equal(JSON.parse(continued.out), 'Space check');
  console.log('PASS hand-back continues the original script after a wait beyond its execution budget');

  const finished = await runCli(['call', 'finish_space',
    JSON.stringify({space_id: spaceId, keep: [], summary: 'Done'})]);
  assert.equal(finished.code, 0, finished.err);
  assert.equal(JSON.parse(finished.out).data.closed, true);
  console.log('PASS finish_space');

  const pinnedUrl = origin + '/pinned';
  const resultUrl = origin + '/result';
  const opened = await fetch(`http://127.0.0.1:${port}/json/new?${encodeURIComponent(pinnedUrl)}`,
                             {method: 'PUT'});
  assert.ok(opened.ok);
  const sidebarTab = (collection, url) => evaluate(sidebarSend,
      `document.querySelector('dao-sidebar-app')?.${collection}?.find(t => t.url === ${JSON.stringify(url)})`);
  const regular = await until(() => sidebarTab('unpinnedTabs_', pinnedUrl), 'regular tab');
  await evaluate(sidebarSend, `chrome.send('pinTab', [${regular.index}])`);
  const pin = await until(() => sidebarTab('pinnedTabs_', pinnedUrl), 'pinned tab');

  const clean = await runCli(['call', 'create_space',
    JSON.stringify({name: 'Clean result', logins: false, url: resultUrl})]);
  assert.equal(clean.code, 0, clean.err);
  const cleanId = JSON.parse(clean.out).data.space_id;
  const listed = await runCli(['call', 'list_tabs', JSON.stringify({space_id: cleanId})]);
  assert.equal(listed.code, 0, listed.err);
  const {tabs, count} = JSON.parse(listed.out).data;
  assert.equal(count, 1);
  assert.deepEqual(tabs.map(t => [t.url, t.index, t.active, t.opened_by]),
                   [[resultUrl, 0, true, 'agent']]);
  const kept = await runCli(['call', 'finish_space',
    JSON.stringify({space_id: cleanId, keep: [tabs[0].tab_id], summary: 'Saved result'})]);
  assert.equal(kept.code, 0, kept.err);
  const result = await until(() => sidebarTab('unpinnedTabs_', resultUrl), 'saved result tab');
  const entry = await until(async () => {
    try {
      const folder = JSON.parse(await readFile(join(profile, 'Default', 'dao_folders.json'), 'utf8'));
      return folder.items.find(item => item.id === 'dao-agent-results')?.children.find(t => t.url === resultUrl);
    } catch (error) {
      if (error.code !== 'ENOENT') throw error;
    }
  }, 'result in the sidebar folder');
  assert.notEqual(entry.tabId, pin.tabId);
  assert.equal(entry.tabId, result.tabId);
  console.log('PASS clean task lists only its tabs and saves the result alongside a pinned tab');
} finally {
  sockets.forEach(socket => socket.close());
  if (child && child.exitCode === null && child.signalCode === null) {
    const exit = new Promise(ok => child.once('exit', ok)); child.kill('SIGTERM'); await exit;
  }
  server.closeAllConnections(); await new Promise(ok => server.close(ok));
  await rm(profile, {recursive: true, force: true});
}
