// Real manager draft/save, shared command persistence, restart and write failure.
// node tests/shared_input_settings_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {createConnection, createServer} from 'node:net';
import {mkdtemp, mkdir, readFile, rmdir, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';

for (const port of [43127, 9222]) {
  const server = createServer();
  await new Promise((r, j) => server.once('error', j).listen(port, '127.0.0.1', r));
  await new Promise(r => server.close(r));
}
const root = await mkdtemp(join(tmpdir(), 'overlay-shared-settings-'));
const executable = resolve(process.argv[2] || 'build/overlay_host.exe');
let child, exitPromise, stderr = '';
const sockets = new Set();
function command(command, args = {}) {
  return new Promise((resolve, reject) => {
    const socket = createConnection(43127, '127.0.0.1'); let data = '';
    socket.setTimeout(8000, () => socket.destroy(Error('timeout: ' + command)));
    socket.on('connect', () => socket.write(JSON.stringify({command, arguments: args}) + '\n'));
    socket.on('error', reject); socket.on('data', chunk => {
      data += chunk; if (!data.includes('\n')) return; socket.end();
      const v = JSON.parse(data.split('\n')[0]);
      v.code ? reject(Error(v.error)) : resolve(JSON.parse(v.result || 'null'));
    });
  });
}
async function eventually(fn, label) {
  let last;
  const end = Date.now() + 20000;
  do {
    try { const value = await fn(); if (value) return value; } catch (e) { last = e; }
    if (child?.exitCode !== null) throw Error('host exited: ' + stderr.slice(-3000));
    await delay(80);
  } while (Date.now() < end);
  throw Error(label + ': ' + (last || 'timed out'));
}
async function start() {
  child = spawn(executable, ['--data-dir=' + root], {windowsHide: true, stdio: ['ignore', 'pipe', 'pipe']});
  exitPromise = new Promise(r => child.once('exit', r));
  child.stdout.resume(); child.stderr.on('data', b => stderr += b);
  await eventually(async () => (await command('overlay.profile.list')).dataRoot === root, 'isolated host ready');
}
async function stop() {
  for (const socket of sockets) socket.close(); sockets.clear();
  if (!child || child.exitCode !== null) return;
  await command('overlay.shutdown').catch(() => {});
  await Promise.race([exitPromise, delay(10000).then(() => {
    if (child.exitCode === null) throw Error('test host shutdown timed out');
  })]);
}
async function manager() {
  await eventually(() => command('overlay.manager.panel.set', {panel: 'settings'}), 'Settings panel ready');
  const target = await eventually(async () => (await (await fetch('http://127.0.0.1:9222/json')).json())
    .find(p => p.url.includes('workspace-manager/index.html')), 'manager CDP target');
  const ws = new WebSocket(target.webSocketDebuggerUrl); sockets.add(ws);
  await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
  let id = 0; const pending = new Map();
  ws.onmessage = e => { const m = JSON.parse(e.data); pending.get(m.id)?.(m); pending.delete(m.id); };
  const call = (method, params = {}) => new Promise((resolve, reject) => {
    const key = ++id, timer = setTimeout(() => { pending.delete(key); reject(Error('CDP timeout')); }, 8000);
    pending.set(key, m => { clearTimeout(timer); m.error ? reject(Error(JSON.stringify(m.error))) : resolve(m.result); });
    ws.send(JSON.stringify({id: key, method, params}));
  });
  const evaluate = async expression => {
    const r = await call('Runtime.evaluate', {expression, returnByValue: true, awaitPromise: true});
    if (r.exceptionDetails) throw Error(JSON.stringify(r.exceptionDetails)); return r.result.value;
  };
  await eventually(() => evaluate('Boolean(document.querySelector("#shared-mouse-input") && document.querySelector("#shared-keyboard-input"))'), 'shared checkbox');
  return {evaluate, call};
}
const saved = async () => JSON.parse(await readFile(join(root, 'settings.json'), 'utf8'));
const modes = v => ({sharedInput: v.sharedInput, sharedMouseInput: v.sharedMouseInput});
const mouseOnly = {sharedInput: false, sharedMouseInput: true};
const keyboardOnly = {sharedInput: true, sharedMouseInput: false};
const off = {sharedInput: false, sharedMouseInput: false};
async function assertActive(expected) {
  assert.deepEqual(modes(await command('overlay.settings.get')), expected);
  assert.deepEqual(modes(await command('overlay.input.status')), expected);
  assert.equal(await command('overlay.input.shared.get'), expected.sharedInput);
}
async function uiModes(ui) {
  return ui.evaluate('({sharedInput:document.querySelector("#shared-keyboard-input").checked,sharedMouseInput:document.querySelector("#shared-mouse-input").checked})');
}
try {
  await start();
  await assertActive(off);
  let ui = await manager();
  assert.deepEqual(await uiModes(ui), off);
  await ui.evaluate('document.querySelector("#shared-mouse-input").click()');
  assert.deepEqual(await uiModes(ui), mouseOnly);
  await assertActive(off); // Checkbox edits only the draft.
  await ui.evaluate('document.querySelector("#settings-save").click()');
  await eventually(async () => (await command('overlay.input.status')).sharedMouseInput, 'mouse-only saved mode applied');
  assert.deepEqual(modes(await saved()), mouseOnly);
  await assertActive(mouseOnly);
  const shot = await ui.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(join(root, 'shared-input-settings.png'), Buffer.from(shot.data, 'base64'));
  await stop(); await start(); ui = await manager();
  await assertActive(mouseOnly);
  assert.deepEqual(await uiModes(ui), mouseOnly, 'startup restores mouse-only state');

  await mkdir(join(root, 'settings.json.tmp'));
  await ui.evaluate('document.querySelector("#shared-mouse-input").click();document.querySelector("#shared-keyboard-input").click();document.querySelector("#settings-save").click()');
  await eventually(() => ui.evaluate('Boolean(document.querySelector(".settings-heading [role=alert]"))'), 'save error shown');
  assert.deepEqual(await uiModes(ui), keyboardOnly, 'failed save retains both drafts');
  await assertActive(mouseOnly);
  assert.deepEqual(modes(await saved()), mouseOnly, 'failed save preserves persisted modes');
  await assert.rejects(command('overlay.input.shared.set', true), /write|rename|save|settings/i);
  await assertActive(mouseOnly);
  await rmdir(join(root, 'settings.json.tmp')); // Empty directory created by this test.
  await ui.evaluate('document.querySelector("#settings-save").click()');
  await eventually(() => command('overlay.input.shared.get'), 'save retry succeeds');
  await assertActive(keyboardOnly);
  await stop(); await start(); ui = await manager();
  await assertActive(keyboardOnly);
  assert.deepEqual(await uiModes(ui), keyboardOnly, 'startup restores keyboard-only state');
  for (const field of ['sharedInput', 'sharedMouseInput']) for (const invalid of [1, 'true', null]) {
    await assert.rejects(command('overlay.settings.update', {[field]: invalid}));
    await assertActive(keyboardOnly);
  }
  assert.equal(await command('overlay.input.shared.set', false), false);
  await assertActive(off);
  await stop(); await start(); ui = await manager();
  await assertActive(off);
  assert.deepEqual(await uiModes(ui), off, 'startup restores both disabled');
  await command('overlay.settings.update', {sharedMouseInput: true});
  assert.equal(await command('overlay.input.shared.set', true), true);
  const both = {sharedInput: true, sharedMouseInput: true};
  await assertActive(both);
  assert.deepEqual(modes(await saved()), both, 'keyboard CLI preserves independently saved mouse setting');
  await stop(); await start(); ui = await manager();
  await assertActive(both);
  assert.deepEqual(await uiModes(ui), both, 'startup restores both enabled');
  console.log('PASS: independent real Settings draft/save, all four restart combinations, write failure/retry, validation and keyboard CLI independence');
} finally {
  await stop().catch(() => { if (child?.exitCode === null) child.kill(); });
  await writeFile(join(root, 'stderr.log'), stderr);
  console.log('Test artifacts: ' + root);
}
