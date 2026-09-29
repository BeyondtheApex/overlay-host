// Opt-in real CEF regression. Stops only the host it starts, never an existing
// user instance. All browser content/data is synthetic and uses a unique root.
// Run: node tests/profile_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {mkdtemp, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {resolve, join} from 'node:path';
import {createConnection, createServer as createTcpServer} from 'node:net';
import {createServer} from 'node:http';
import {once} from 'node:events';
import {setTimeout as delay} from 'node:timers/promises';

const executable = resolve(process.argv[2] || 'build/overlay_host.exe');
const root = await mkdtemp(join(tmpdir(), 'overlay-profile-runtime-'));
let child;
let exitPromise;
let stderr = '';
let launch = 0;
const sockets = new Set();

async function freePort(port) {
  const server = createTcpServer();
  await new Promise((res, rej) => server.once('error', rej).listen(port, '127.0.0.1', res));
  await new Promise(res => server.close(res));
}
async function eventually(action, description, timeout = 20000) {
  const until = Date.now() + timeout;
  let last;
  do {
    try { const result = await action(); if (result) return result; }
    catch (error) { last = error; }
    if (child && child.exitCode !== null) throw new Error(`host exited ${child.exitCode}: ${stderr.slice(-3000)}`);
    await delay(100);
  } while (Date.now() < until);
  throw new Error(`Timed out: ${description}: ${last || ''}`);
}
function command(command, args = {}) {
  return new Promise((res, rej) => {
    const socket = createConnection({host: '127.0.0.1', port: 43127});
    let received = '';
    socket.setTimeout(15000, () => socket.destroy(new Error(`command timeout: ${command}`)));
    socket.once('error', rej);
    socket.once('connect', () => socket.write(JSON.stringify({command, arguments: args}) + '\n'));
    socket.on('data', chunk => {
      received += chunk;
      if (!received.includes('\n')) return;
      socket.end();
      try {
        const value = JSON.parse(received.split('\n')[0]);
        if (value.code !== 0) throw new Error(JSON.stringify(value));
        res(value.result ? JSON.parse(value.result) : null);
      } catch (error) { rej(error); }
    });
  });
}
async function targets() {
  return (await fetch('http://127.0.0.1:9222/json', {signal: AbortSignal.timeout(3000)})).json();
}
async function cdp(target) {
  const socket = new WebSocket(target.webSocketDebuggerUrl);
  sockets.add(socket);
  await once(socket, 'open');
  let next = 0;
  const pending = new Map();
  socket.onmessage = event => {
    const value = JSON.parse(event.data);
    const callback = pending.get(value.id);
    if (!callback) return;
    pending.delete(value.id);
    clearTimeout(callback.timer);
    if (value.error) callback.reject(new Error(JSON.stringify(value.error)));
    else callback.resolve(value.result);
  };
  return {
    call(method, params = {}) {
      return new Promise((resolve, reject) => {
        const id = ++next;
        const timer = setTimeout(() => { pending.delete(id); reject(new Error(`CDP timeout: ${method}`)); }, 10000);
        pending.set(id, {resolve, reject, timer});
        socket.send(JSON.stringify({id, method, params}));
      });
    },
    async evaluate(expression) {
      const response = await this.call('Runtime.evaluate', {expression, returnByValue: true, awaitPromise: true});
      if (response.exceptionDetails) throw new Error(JSON.stringify(response.exceptionDetails));
      return response.result.value;
    },
    close() { socket.close(); sockets.delete(socket); }
  };
}
async function start(dataRoot) {
  stderr = '';
  child = spawn(executable, [`--data-dir=${dataRoot}`], {cwd: root, windowsHide: true, stdio: ['ignore', 'pipe', 'pipe']});
  exitPromise = once(child, 'exit');
  child.stdout.resume();
  child.stderr.on('data', data => { stderr += data; });
  await eventually(async () => {
    const p = await command('overlay.profile.list');
    assert.equal(resolve(p.dataRoot), resolve(dataRoot));
    return (await command('overlay.window.list')).length && (await targets()).some(t => t.url.includes('workspace_manager/index.html'));
  }, 'manager startup');
  console.log('started', ++launch, (await command('overlay.profile.list')).active);
}
async function stop() {
  for (const socket of sockets) socket.close();
  sockets.clear();
  await command('overlay.shutdown');
  const outcome = await Promise.race([exitPromise, delay(20000).then(() => { throw new Error('host shutdown timed out'); })]);
  assert.equal(outcome[0], 0, stderr.slice(-3000));
  assert(!/Cannot create profile at path/i.test(stderr), stderr);
  await writeFile(join(root, `host-${launch}.stderr.log`), stderr);
  child = undefined;
}
const http = createServer((request, response) => {
  response.setHeader('Content-Type', 'text/html');
  response.end('<!doctype html><title>Profile persistence regression</title><p>Local synthetic profile test</p>');
});

try {
  await freePort(43127);
  await freePort(9222);
  http.listen(0, '127.0.0.1');
  await once(http, 'listening');
  const url = `http://127.0.0.1:${http.address().port}/storage`;
  const fresh = join(root, 'fresh');
  await start(fresh);
  assert.equal((await command('overlay.profile.list')).browserPath, join(fresh, 'chromium', 'Default'));
  const workspace = await command('overlay.workspace.create', {name: 'Persisted selection'});
  const tab = await command('overlay.tab.create', {workspace: workspace.workspace, url, width: 948, height: 672});
  await command('overlay.tab.select', {workspace: workspace.workspace, tab: tab.tab});
  const browser = await cdp(await eventually(async () => (await targets()).find(t => t.url === url), 'browser tab'));
  assert.equal(await browser.evaluate(`localStorage.getItem('profile-test')`), null);
  await browser.evaluate(`localStorage.setItem('profile-test', 'default-marker'); document.cookie = 'profile-test=default-marker; Max-Age=86400; Path=/'; true`);
  browser.close();
  const managerTarget = (await targets()).find(t => t.url.includes('workspace_manager/index.html'));
  const manager = await cdp(managerTarget);
  await eventually(() => manager.evaluate(`document.querySelectorAll('button').length > 0`), 'manager React loaded');
  await manager.evaluate(`document.querySelectorAll('.main-nav button')[2].click(); true`);
  await eventually(() => manager.evaluate(`Boolean(document.querySelector('#browser-profile'))`), 'settings profile controls');
  const screenshot = await manager.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(join(root, 'settings-desktop.png'), Buffer.from(screenshot.data, 'base64'));
  const managerWindow = (await command('overlay.window.list'))[0];
  await command('overlay.window.resize', {window: managerWindow.window, x: 100, y: 100, width: 480, height: 800});
  await eventually(() => manager.evaluate(`innerWidth === 480 && innerHeight === 800`), 'narrow manager resize');
  assert.equal(await manager.evaluate(`document.documentElement.scrollWidth <= innerWidth`), true);
  const narrowScreenshot = await manager.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(join(root, 'settings-narrow.png'), Buffer.from(narrowScreenshot.data, 'base64'));
  await command('overlay.window.resize', {window: managerWindow.window, x: 100, y: 100,
    width: managerWindow.width, height: managerWindow.height});
  await eventually(() => manager.evaluate(`innerWidth === ${managerWindow.width} && innerHeight === ${managerWindow.height}`), 'manager size restore');
  await manager.evaluate(`document.querySelector('input[aria-label="Profile ID"]').focus(); true`);
  await manager.call('Input.insertText', {text: 'ui'});
  await eventually(() => manager.evaluate(`document.querySelector('input[aria-label="Profile ID"]').value === 'ui'`), 'UI profile ID input');
  await manager.evaluate(`document.querySelector('input[aria-label="Profile display name"]').focus(); true`);
  await manager.call('Input.insertText', {text: 'UI profile'});
  await eventually(() => manager.evaluate(`document.querySelector('input[aria-label="Profile display name"]').value === 'UI profile'`), 'UI display name input');
  const createState = await manager.evaluate(`({url: location.href, title: document.title,
    active: document.activeElement?.outerHTML, settings: Boolean(document.querySelector('.settings-page')),
    inputs: [...document.querySelectorAll('.profile-control input')].map(input => input.value),
    buttons: [...document.querySelectorAll('.profile-control button')].map(button => button.textContent)})`);
  assert(createState.settings && createState.inputs.join('|') === 'ui|UI profile' && createState.buttons.includes('Create'), JSON.stringify(createState));
  await manager.evaluate(`document.querySelector('.profile-control button').click(); true`);
  await eventually(async () => (await command('overlay.profile.list')).profiles.some(p => p.id === 'ui'), 'UI profile creation');
  await manager.evaluate(`(() => {
    const select = document.querySelector('#browser-profile');
    select.value = 'ui'; select.dispatchEvent(new Event('change', {bubbles: true}));
    return true;
  })()`);
  await eventually(async () => (await command('overlay.profile.list')).selected === 'ui', 'UI profile selection');
  assert.equal((await command('overlay.profile.list')).active, 'default');
  await manager.evaluate(`(() => {
    const select = document.querySelector('#browser-profile');
    select.value = 'default'; select.dispatchEvent(new Event('change', {bubbles: true}));
    return true;
  })()`);
  await eventually(async () => (await command('overlay.profile.list')).selected === 'default', 'UI profile reset');
  const window = (await command('overlay.window.list'))[0];
  await command('overlay.window.maximize', {window: window.window});
  await eventually(async () => (await command('overlay.window.list'))[0].maximized, 'maximize');
  await command('overlay.window.restore', {window: window.window});
  await eventually(async () => !(await command('overlay.window.list'))[0].maximized, 'restore');
  assert.equal(await manager.evaluate(`document.documentElement.scrollWidth <= innerWidth`), true);
  // Visit exactly the same origin inside the manager RequestContext to test
  // storage isolation, not just the ordinary same-origin policy.
  await manager.call('Page.navigate', {url});
  await eventually(() => manager.evaluate(`location.href === ${JSON.stringify(url)}`), 'manager navigation');
  assert.equal(await manager.evaluate(`localStorage.getItem('profile-test')`), null);
  assert.equal(await manager.evaluate(`document.cookie`), '');
  await manager.call('Page.navigate', {url: managerTarget.url});
  manager.close();
  await stop();

  await start(fresh);
  assert.equal((await command('overlay.browser.session')).activeWorkspace, workspace.workspace);
  let page = await cdp(await eventually(async () => (await targets()).find(t => t.url === url), 'restored active tab'));
  assert.equal(await page.evaluate(`localStorage.getItem('profile-test')`), 'default-marker');
  assert.match(await page.evaluate(`document.cookie`), /profile-test=default-marker/);
  page.close();
  await command('overlay.profile.create', {id: 'work', name: 'Work'});
  const selection = await command('overlay.profile.select', {id: 'work'});
  assert.equal(selection.active, 'default');
  assert.equal(selection.restartRequired, true);
  await stop();

  await start(fresh);
  assert.equal((await command('overlay.profile.list')).active, 'work');
  assert(!(await command('overlay.workspace.list')).some(w => w.name === 'Persisted selection'));
  const workspaces = await command('overlay.workspace.list');
  await command('overlay.tab.create', {workspace: workspaces[0].id, url, width: 948, height: 672});
  page = await cdp(await eventually(async () => (await targets()).find(t => t.url === url), 'work profile tab'));
  assert.equal(await page.evaluate(`localStorage.getItem('profile-test')`), null);
  assert.equal(await page.evaluate(`document.cookie`), '');
  await page.evaluate(`localStorage.setItem('profile-test', 'work-marker'); true`);
  page.close();
  await command('overlay.profile.select', {id: 'default'});
  await stop();

  await start(fresh);
  page = await cdp(await eventually(async () => (await targets()).find(t => t.url === url), 'return to default'));
  assert.equal(await page.evaluate(`localStorage.getItem('profile-test')`), 'default-marker');
  page.close();
  await stop();
  console.log('PASS: restart persistence, profile and manager isolation, selection restore, window state commands');
} finally {
  for (const socket of sockets) socket.close();
  if (child && child.exitCode === null) {
    try { await command('overlay.shutdown'); await Promise.race([exitPromise, delay(5000)]); } catch {}
    if (child.exitCode === null) child.kill();
  }
  http.close();
  console.log(`Synthetic test data and logs retained at ${root}`);
}
