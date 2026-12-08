// Opt-in real CEF regression. Stops only the host it starts, never an existing
// user instance. All browser content/data is synthetic and uses a unique root.
// Run: node tests/profile_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {installPageFixture, fixtureId} from './runtime_page_fixture.mjs';
import {spawn} from 'node:child_process';
import {mkdtemp, readFile, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {basename, resolve, join} from 'node:path';
import {DatabaseSync} from 'node:sqlite';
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
    return (await command('overlay.window.list')).length && (await targets()).some(t => t.url.startsWith('ovl-plugin://workspace-manager/index.html'));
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
  if (request.url === '/download') {
    response.writeHead(200, {'Content-Type': 'application/octet-stream',
      'Content-Disposition': "attachment; filename*=UTF-8''%E6%8A%A5%E5%91%8A.txt"});
    response.end('synthetic download');
    return;
  }
  if (request.url === '/slow') {
    response.writeHead(200, {'Content-Type': 'application/octet-stream',
      'Content-Disposition': 'attachment; filename="slow.bin"', 'Content-Length': 10000000});
    response.write(Buffer.alloc(1024));
    const timer = setInterval(() => response.write(Buffer.alloc(1024)), 250);
    response.on('close', () => clearInterval(timer));
    return;
  }
  response.setHeader('Content-Type', 'text/html');
  response.end('<!doctype html><title>Profile persistence regression</title><p>Local synthetic profile test</p>');
});

async function tabState(id) {
  return (await command('overlay.workspace.list')).flatMap(workspace => workspace.tabs).find(tab => tab.id === id);
}
async function startDownload(browser, path, after = 0) {
  await browser.evaluate(`(() => {
    document.querySelector('#download-fixture')?.remove();
    const link = document.createElement('a'); link.id = 'download-fixture';
    link.href = ${JSON.stringify(path)}; link.textContent = 'Download fixture';
    link.style.cssText = 'position:fixed;left:10px;top:10px;width:180px;height:40px;z-index:9999;background:white;display:block';
    document.body.append(link); return true;
  })()`);
  // Use input events: Chromium's multiple-download limiter requires a real
  // browser interaction, not repeated programmatic anchor.click() calls.
  await browser.call('Input.dispatchMouseEvent', {type: 'mouseMoved', x: 40, y: 25});
  await browser.call('Input.dispatchMouseEvent', {type: 'mousePressed', x: 40, y: 25, button: 'left', clickCount: 1});
  await browser.call('Input.dispatchMouseEvent', {type: 'mouseReleased', x: 40, y: 25, button: 'left', clickCount: 1});
  return eventually(async () => (await command('overlay.download.list')).find(item => item.id > after), `download ${path}`);
}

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
  const resources = await command('overlay.runtime.inventory');
  assert.equal(resources.pages.find(page => page.id === tab.page)?.category, 'browser');
  assert.equal(resources.pages.find(page => page.id === tab.page)?.owner, '');
  assert(!resources.runtimes.find(item => item.id === 'workspace-manager')?.pages.includes(tab.page),
    'Browser Tab must not be counted as a manager Page');
  const browser = await cdp(await eventually(async () => (await targets()).find(t => t.url === url), 'browser tab'));
  assert.equal(await browser.evaluate(`localStorage.getItem('profile-test')`), null);
  await browser.evaluate(`localStorage.setItem('profile-test', 'default-marker'); document.cookie = 'profile-test=default-marker; Max-Age=86400; Path=/'; true`);
  const managerTarget = (await targets()).find(t => t.url.startsWith('ovl-plugin://workspace-manager/index.html'));
  const manager = await cdp(managerTarget);
  await eventually(() => manager.evaluate(`document.querySelectorAll('button').length > 0`), 'manager React loaded');
  await command('overlay.tab.pin', {tab: tab.tab, pinned: true});
  await manager.call('Page.reload');
  await eventually(() => manager.evaluate(`document.querySelectorAll('.main-nav button').length > 0`), 'manager reload');
  await manager.evaluate(`[...document.querySelectorAll('.main-nav button')].find(button => button.textContent === 'Scene').click(); true`);
  await eventually(() => manager.evaluate(`Boolean([...document.querySelectorAll('.resource-view-group')]
    .find(group => group.querySelector('h2')?.textContent.startsWith('Browser Views'))
    ?.querySelector('.resource-view .resource-placement'))`), 'scene editor');
  await manager.evaluate(`(() => {
    const row = [...document.querySelectorAll('.resource-view-group')]
      .find(group => group.querySelector('h2')?.textContent.startsWith('Browser Views'))
      .querySelector('.resource-view:has(.resource-placement)');
    const inputs = row.querySelectorAll('input[type="number"]');
    inputs[0].value = '321'; inputs[1].value = '-123'; inputs[5].value = '15';
    [...row.querySelectorAll('button')].find(button => button.textContent === 'Apply position').click();
    return true;
  })()`);
  await eventually(async () => (await tabState(tab.tab)).transform[12] === 321, 'persist browser placement from Scene UI');
  const placed = await tabState(tab.tab);
  const savedTransform = placed.transform;
  assert.equal(savedTransform[13], -123);
  const sceneScreenshot = await manager.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(join(root, 'scene-desktop.png'), Buffer.from(sceneScreenshot.data, 'base64'));
  await manager.evaluate(`(() => {
    const group = [...document.querySelectorAll('.resource-view-group')]
      .find(item => item.querySelector('h2')?.textContent.startsWith('Browser Views'));
    group.querySelector('.resource-view:has(.resource-placement) button').click();
    return true;
  })()`);
  await eventually(async () => !(await tabState(tab.tab)).pinned, 'unpin browser tab from Scene UI');
  await command('overlay.tab.pin', {tab: tab.tab, pinned: true});
  assert.deepEqual((await tabState(tab.tab)).transform, savedTransform);
  await installPageFixture(command, root);
  const pluginPages = await command('overlay.plugin.pages.list');
  const browserPages = new Set((await command('overlay.workspace.list')).flatMap(w => w.tabs).map(t => t.page));
  assert(!pluginPages.some(item => browserPages.has(item.page)), 'browser tabs must not appear as plugin pages');
  const pluginPage = pluginPages.find(item => item.owner === fixtureId);
  assert(pluginPage, 'fixture plugin Page is required for scene regression');
  const pluginTransform = pluginPage.transform.slice();
  pluginTransform[12] = -333; pluginTransform[13] = 145;
  await command('overlay.plugin.page.view.update', {page: pluginPage.page, matrix: pluginTransform, visible: true});
  await command('overlay.plugin.page.view.update', {page: pluginPage.page, opacity: 0.5, interactive: false});
  let changedPlugin = (await command('overlay.plugin.pages.list')).find(item => item.page === pluginPage.page);
  assert.deepEqual(changedPlugin.transform, pluginTransform);
  assert.equal(changedPlugin.opacity, 0.5);
  assert.equal(changedPlugin.interactive, false);
  await command('overlay.plugin.page.view.update', {page: pluginPage.page, visible: false});
  const hiddenView = (await command('overlay.runtime.inventory')).views.find(view => view.page === pluginPage.page);
  assert(hiddenView?.canTransform && hiddenView?.canHide, 'hidden plugin View must remain manageable');
  const hiddenTransform = pluginTransform.slice(); hiddenTransform[12] = -334;
  await command('overlay.runtime.view.transform', {view: hiddenView.id, matrix: hiddenTransform});
  await command('overlay.plugin.page.view.update', {page: pluginPage.page, visible: true});
  changedPlugin = (await command('overlay.plugin.pages.list')).find(item => item.page === pluginPage.page);
  assert.deepEqual(changedPlugin.transform, hiddenTransform);
  await command('overlay.plugin.page.view.update', {page: pluginPage.page, visible: false});

  await manager.evaluate(`document.querySelector('.main-nav button').click(); true`);
  const managerWindow = (await command('overlay.window.list'))[0];
  const tabScene = await command('overlay.page.scene', {page: tab.page});
  const consumerView = await eventually(async () => (await command('overlay.scene.query')).views.find(
    view => view.surface === tabScene.surface && view.output === managerWindow.output), 'browser consumer');
  await command('overlay.window.resize', {window: managerWindow.window, x: 100, y: 100, width: 800, height: 600});
  await eventually(() => manager.evaluate('innerWidth === 800 && innerHeight === 600'), 'manager consumer resize');
  // The pinned desktop overlay is the authoritative renderer. Resizing the
  // manager consumer changes only that consumer's rectangle and must not
  // resample the browser Page to the manager window.
  await eventually(() => browser.evaluate('innerWidth === 948 && innerHeight === 672'), 'CEF browser viewport remains overlay size');
  let scene = await command('overlay.scene.query');
  let consumerNode = scene.nodes.find(node => node.id === consumerView.node);
  assert.equal(consumerNode.matrix[0], 548);
  assert.equal(consumerNode.matrix[5], 512);
  assert.deepEqual(scene.nodes.find(node => node.id === tabScene.node).matrix, savedTransform, 'resizing a consumer must preserve the pinned sibling');
  await command('overlay.window.resize', {window: managerWindow.window, x: 100, y: 100,
    width: managerWindow.width, height: managerWindow.height});
  await eventually(() => browser.evaluate('innerWidth === 948 && innerHeight === 672'), 'browser viewport restored');
  console.log('PASS: Scene UI persistence, pin/unpin, independent consumer resize, plugin partial updates');

  await manager.evaluate(`[...document.querySelectorAll('.main-nav button')].find(button => button.textContent === 'Runtime').click(); true`);
  await eventually(() => manager.evaluate(`Boolean(document.querySelector('.resource-owner'))`), 'Runtime owners');
  const runtimeScreenshot = await manager.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(join(root, 'runtime-desktop.png'), Buffer.from(runtimeScreenshot.data, 'base64'));
  await manager.evaluate(`[...document.querySelectorAll('.main-nav button')].find(button => button.textContent === 'Settings').click(); true`);
  await eventually(() => manager.evaluate(`Boolean(document.querySelector('#browser-profile'))`), 'settings profile controls');
  const screenshot = await manager.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(join(root, 'settings-desktop.png'), Buffer.from(screenshot.data, 'base64'));
  await command('overlay.window.resize', {window: managerWindow.window, x: 100, y: 100, width: 480, height: 800});
  await eventually(() => manager.evaluate(`innerWidth === 480 && innerHeight === 800`), 'narrow manager resize');
  assert.equal(await manager.evaluate(`document.documentElement.scrollWidth <= innerWidth`), true);
  await manager.evaluate(`[...document.querySelectorAll('.main-nav button')].find(button => button.textContent === 'Runtime').click(); true`);
  await eventually(() => manager.evaluate(`Boolean(document.querySelector('.resource-owner'))`), 'narrow Runtime owners');
  assert.equal(await manager.evaluate(`document.documentElement.scrollWidth <= innerWidth`), true);
  const narrowRuntime = await manager.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(join(root, 'runtime-narrow.png'), Buffer.from(narrowRuntime.data, 'base64'));
  await manager.evaluate(`[...document.querySelectorAll('.main-nav button')].find(button => button.textContent === 'Settings').click(); true`);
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
  await eventually(() => manager.evaluate(`Array.from(document.querySelector('#browser-profile').options).some(option => option.value === 'ui')`), 'new profile rendered in selector');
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

  const downloadDirectory = join(fresh, 'downloads-\u4e2d\u6587');
  await command('overlay.settings.update', {downloadDirectory});
  let download = await startDownload(browser, '/download');
  download = await eventually(async () => (await command('overlay.download.list')).find(item => item.id === download.id && item.state === 'complete'), 'Unicode download complete');
  assert.equal(download.path, join(downloadDirectory, '\u62a5\u544a.txt'));
  assert.equal(await readFile(download.path, 'utf8'), 'synthetic download');
  assert.equal((await tabState(tab.tab)).url, url, 'a download must not replace the restorable tab URL');
  let duplicate = await startDownload(browser, '/download', download.id);
  duplicate = await eventually(async () => (await command('overlay.download.list')).find(item => item.id === duplicate.id && item.state === 'complete'), 'duplicate Unicode download complete');
  assert.equal(basename(duplicate.path), '\u62a5\u544a (1).txt');
  assert.equal(await readFile(duplicate.path, 'utf8'), 'synthetic download');
  const canceled = await startDownload(browser, '/slow', duplicate.id);
  await eventually(() => command('overlay.download.cancel', {id: canceled.id}), 'active download cancellation');
  await eventually(async () => (await command('overlay.download.list')).find(item => item.id === canceled.id && item.state === 'canceled'), 'canceled download state');
  const interrupted = await startDownload(browser, '/slow', canceled.id);
  const archived = await command('overlay.tab.create', {workspace: workspace.workspace, url: 'about:blank', title: 'Archive fixture'});
  await command('overlay.tab.select', {workspace: workspace.workspace, tab: tab.tab});
  browser.close();
  await stop();

  // Simulate a tab that was archived long ago without changing the wall clock.
  const db = new DatabaseSync(join(fresh, 'profiles', 'profile-default', 'browser.db'));
  db.prepare('UPDATE tabs SET archived=1,last_used=? WHERE id=?').run(Math.floor(Date.now() / 1000) - 40 * 86400, archived.tab);
  db.close();

  await start(fresh);
  assert.equal((await command('overlay.browser.session')).activeWorkspace, workspace.workspace);
  const restoredTab = await tabState(tab.tab);
  assert.equal(restoredTab.pinned, true);
  assert.equal(restoredTab.visible, true, 'restored pinned View must be bound to the desktop Output');
  assert.deepEqual(restoredTab.transform, savedTransform);
  const restoredScene = await command('overlay.scene.query');
  assert.deepEqual(restoredScene.nodes.find(node => node.id === restoredTab.node).matrix, savedTransform);
  const restoredDownloads = await command('overlay.download.list');
  assert.equal(restoredDownloads.find(item => item.id === interrupted.id).state, 'interrupted');
  assert.equal(restoredDownloads.find(item => item.id === canceled.id).state, 'canceled');
  assert.equal(restoredDownloads.find(item => item.id === download.id).state, 'complete');
  assert(!restoredDownloads.some(item => item.state === 'in-progress' || item.state === 'pending'));
  await assert.rejects(command('overlay.download.cancel', {id: interrupted.id}), /no longer active/);
  assert((await command('overlay.archive.list')).some(item => item.id === archived.tab));
  await command('overlay.archive.restore', {tab: archived.tab});
  await delay(2200);
  assert(!(await command('overlay.archive.list')).some(item => item.id === archived.tab), 'restored tab must survive lifecycle ticks while unobserved');
  await command('overlay.tab.select', {workspace: workspace.workspace, tab: tab.tab});
  console.log('PASS: pinned restart, archive restore, Unicode download paths, interrupted download recovery');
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
  await writeFile(join(root, 'last-host.stderr.log'), stderr);
  for (const socket of sockets) socket.close();
  if (child && child.exitCode === null) {
    try { await command('overlay.shutdown'); await Promise.race([exitPromise, delay(5000)]); } catch {}
    if (child.exitCode === null) child.kill();
  }
  http.closeAllConnections();
  http.close();
  console.log(`Synthetic test data and logs retained at ${root}`);
}
