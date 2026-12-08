// Restart regression against the real host/CEF, using only an isolated profile.
// node tests/view_persistence_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {installPageFixture, fixtureId} from './runtime_page_fixture.mjs';
import {spawn, execFileSync} from 'node:child_process';
import {createConnection, createServer as netServer} from 'node:net';
import {createServer} from 'node:http';
import {mkdtemp, readFile, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {geometry, corners} from '../plugins/view_editor/geometry.mjs';

const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
async function command(command, args = {}) {
  return new Promise((resolve, reject) => {
    const socket = createConnection(43127, '127.0.0.1'); let data = '';
    socket.setTimeout(8000, () => socket.destroy(Error('timeout: ' + command)));
    socket.on('connect', () => socket.write(JSON.stringify({command, arguments: args}) + '\n'));
    socket.on('error', reject);
    socket.on('data', chunk => {
      data += chunk; if (!data.includes('\n')) return;
      socket.end(); const result = JSON.parse(data.split('\n')[0]);
      result.code ? reject(Error(result.error)) : resolve(JSON.parse(result.result || 'null'));
    });
  });
}
async function eventually(fn, label) {
  let error;
  for (let i = 0; i < 200; ++i) {
    try { const value = await fn(); if (value) return value; } catch (e) { error = e; }
    await delay(50);
  }
  throw Error(label + ': ' + (error || 'timed out'));
}
for (const port of [43127, 9222]) {
  const server = netServer(); await new Promise((r, j) => server.once('error', j).listen(port, '127.0.0.1', r));
  await new Promise(r => server.close(r));
}
const root = await mkdtemp(join(tmpdir(), 'overlay-view-persistence-'));
const exe = resolve(process.argv[2] || 'build/overlay_host.exe');
const server = createServer((req, res) => { res.setHeader('Content-Type', 'text/html'); res.end('<h1>Persistence fixture</h1><input id="entry"><button onclick="this.textContent=\'Clicked\'">Click</button>'); });
await new Promise(r => server.listen(0, '127.0.0.1', r));
const url = `http://127.0.0.1:${server.address().port}/`;
let child, exited, stderr = '';
async function start(profile = '') {
  child = spawn(exe, ['--data-dir=' + root, ...(profile ? ['--profile=' + profile] : [])], {windowsHide: true, stdio: ['ignore', 'pipe', 'pipe']});
  exited = new Promise(r => child.once('exit', r));
  child.stdout.resume(); child.stderr.on('data', b => stderr += b);
  await eventually(() => command('markdown-container.status'), 'plugins ready');
  await eventually(async () => (await command('overlay.package.list'))
    .filter(item => item.enabled && !item.shadowed).every(item => item.active), 'catalog restore');
}
async function stop(force = false) {
  if (!child || child.exitCode !== null) return;
  if (force) execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], {windowsHide: true, stdio: 'ignore'});
  else await command('overlay.shutdown').catch(() => {});
  await Promise.race([exited, delay(8000).then(() => { if (child.exitCode === null) throw Error('host failed to exit'); })]);
}
const inventory = () => command('overlay.runtime.inventory');
const fixture = async () => (await inventory()).views.find(v => v.owner === fixtureId && v.canTransform);
const markdown = () => eventually(async () => { const s = await command('markdown-container.status'); if (s.error) throw Error(s.error); return s.toolbarView && s; }, 'Markdown ready');
const matrix = (w, h, x, y) => [w, 0, 0, 0, 0, h, 0, 0, 0, 0, 1, 0, x, y, 100, 1];
const near = (actual, expected, label) => assert(actual.length === expected.length && actual.every((x, i) => Math.abs(x - expected[i]) < .001), label + ': ' + JSON.stringify(actual));
const mdMatrix = matrix(790, 510, -380, -95), fixtureMatrix = matrix(680, 430, 420, 205), tabMatrix = matrix(610, 390, 335, -290);
async function assertViews(hidden = false) {
  const state = await markdown();
  const inv = await inventory(), md = inv.views.find(v => v.id === state.view), s = await fixture();
  const browser = inv.views.find(v => v.tab === tab);
  near(md.transform, mdMatrix, 'Markdown transform'); near(s.transform, fixtureMatrix, 'fixture plugin transform'); near(browser.transform, tabMatrix, 'browser transform');
  assert.equal(md.visible, !hidden); assert(Math.abs(md.opacity - .72) < .001); assert.equal(md.topmost, false);
  assert(Math.abs(s.opacity - .84) < .001); assert.equal(s.interactive, false);
  assert(Math.abs(browser.opacity - .91) < .001);
  await eventually(async () => Math.abs((await command('overlay.page.status', {page: state.page})).zoomLevel - 1.25) < .001, 'Markdown zoom');
  await eventually(async () => Math.abs((await command('overlay.page.status', {page: browser.page})).zoomLevel - .5) < .001, 'browser zoom');
  assert.equal(state.activeTab, 'notes'); assert.equal(state.tabs.length, 2);
  assert.equal(state.tabs.find(t => t.id === 'notes').markdown, '# Notes\n\n$E=mc^2$');
  assert.equal(state.tabs.find(t => t.id === 'main').scrollSpeed, 23);
  assert.equal(inv.views.filter(v => v.owner === 'markdown-container' && !v.automatic).length, 1);
  if (!hidden) {
    const scene = await command('overlay.scene.query');
    const g = geometry(scene, state.view), toolbar = geometry(scene, state.toolbarView);
    const a = corners(g), b = corners(toolbar);
    near(a[0], b[3], 'toolbar left attachment'); near(a[1], b[2], 'toolbar right attachment');
    await eventually(async () => { const scene = await command('overlay.scene.query'); return scene.surfaces.find(s => s.id === md.surface)?.generation > 0; }, 'restored frame');
  }
  return state;
}
let tab;
try {
  await start();
  await installPageFixture(command, root);
  const initialFixture = await eventually(fixture, 'fixture View');
  await command('overlay.view.transform', {view: initialFixture.id, matrix: fixtureMatrix});
  await command('overlay.view.update', {view: initialFixture.id, opacity: .84, interactive: false});
  await command('markdown-container.show', {markdown: '# Main\n\n```mermaid\nflowchart LR\n A --> B\n```', autoScroll: false, scrollSpeed: 23});
  let md = await markdown();
  await command('markdown-container.tab.create', {tabId: 'notes', title: 'Notes', markdown: '# Notes\n\n$E=mc^2$', autoScroll: false});
  await command('view-editor.open', {view: md.view});
  await eventually(async () => (await command('view-editor.status')).target === md.view, 'editor open');
  const before = (await inventory()).views.find(v => v.id === md.view).transform;
  await command('view-editor.apply', {view: md.view, expected: before, matrix: mdMatrix, opacity: .72, zoomLevel: 1.25});
  await command('view-editor.close');
  await command('overlay.view.update', {view: md.view, topmost: false});
  const workspace = (await command('overlay.workspace.list'))[0].id;
  const added = await command('overlay.tab.create', {workspace, url}); tab = added.tab;
  await command('overlay.tab.pin', {tab, pinned: true});
  let browser = (await inventory()).views.find(v => v.tab === tab);
  await command('overlay.view.transform', {view: browser.id, matrix: tabMatrix});
  await command('overlay.view.update', {view: browser.id, opacity: .91});
  await eventually(async () => (await command('overlay.page.status', {page: browser.page})).browserCreated, 'browser created');
  await command('overlay.page.zoom.set', {page: browser.page, level: .5});
  await delay(250);
  await stop(); await start();
  md = await assertViews();
  console.log('PASS graceful restart: editor placement, dimensions, display settings, zoom, Markdown tabs and toolbar attachment');
  await command('overlay.view.update', {view: md.view, visible: false});
  await stop(true); await start();
  md = await assertViews(true);
  await command('markdown-container.show');
  await eventually(async () => (await inventory()).views.find(v => v.id === md.view)?.visible, 'show hidden session');
  assert.equal((await inventory()).views.find(v => v.id === md.view).topmost, false, 'show preserves other user settings');
  console.log('PASS forced termination: committed settings survive; hidden View stays hidden and can reopen');
  const saved = JSON.parse(await readFile(join(root, 'profiles/profile-default/views.json'), 'utf8'));
  assert.deepEqual(Object.keys(saved.views).sort(), ['plugin:markdown-container:container', `plugin:${fixtureId}:main`, `tab:${tab}`].sort());
  await command('overlay.profile.create', {id: 'other', name: 'Other'});
  await stop(); await start('other');
  assert.equal((await command('markdown-container.status')).page, 0);
  assert.equal((await fixture()).transform[12], 0);
  console.log('PASS profile isolation and no persisted Switcher/View Edit/toolbar geometry');
  await stop(); await start(); await assertViews();
  await command('markdown-container.destroy');
  await eventually(async () => (await command('markdown-container.status')).page === 0, 'destroy');
  await stop(); await start();
  assert.equal((await command('markdown-container.status')).page, 0);
  await command('markdown-container.show');
  await assertViews();
  console.log('PASS explicit destroy prevents auto-open; reopening retains content and placement');
  await writeFile(resolve('build/view-persistence-result.json'), JSON.stringify({root, saved, inventory: await inventory(), markdown: await markdown()}, null, 2));
} finally {
  await stop().catch(() => { if (child?.exitCode === null) execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], {windowsHide: true, stdio: 'ignore'}); });
  await new Promise(r => server.close(r));
  await writeFile(join(root, 'stderr.log'), stderr);
  console.log('Test artifacts: ' + root);
}
