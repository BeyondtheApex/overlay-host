// Real compositor pixels, Win32 passthrough/capture, settings sliders and restart.
// node tests/desktop_bounds_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {spawn, execFileSync} from 'node:child_process';
import {createConnection, createServer as netServer} from 'node:net';
import {createServer} from 'node:http';
import {mkdtemp, readFile, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';

const delay = ms => new Promise(r => setTimeout(r, ms));
async function command(command, args = {}) {
  return new Promise((resolve, reject) => {
    const socket = createConnection(43127, '127.0.0.1'); let data = '';
    socket.setTimeout(8000, () => socket.destroy(Error('timeout: ' + command)));
    socket.on('connect', () => socket.write(JSON.stringify({command, arguments: args}) + '\n'));
    socket.on('error', reject); socket.on('data', chunk => {
      data += chunk; if (!data.includes('\n')) return; socket.end();
      const v = JSON.parse(data.split('\n')[0]); v.code ? reject(Error(v.error)) : resolve(JSON.parse(v.result || 'null'));
    });
  });
}
async function eventually(fn, label) {
  let error;
  for (let i = 0; i < 150; ++i) { try { const result = await fn(); if (result) return result; } catch (e) { error = e; } await delay(60); }
  throw Error(label + ': ' + (error || 'timed out'));
}
const sockets = new Set();
async function connect(match) {
  const p = (await (await fetch('http://127.0.0.1:9222/json')).json()).find(p => p.url.includes(match));
  if (!p) throw Error('missing ' + match);
  const ws = new WebSocket(p.webSocketDebuggerUrl); await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
  sockets.add(ws); let id = 0; const pending = new Map();
  ws.onmessage = e => { const m = JSON.parse(e.data); pending.get(m.id)?.(m); pending.delete(m.id); };
  const call = (method, params = {}) => new Promise((resolve, reject) => {
    const key = ++id, timer = setTimeout(() => { pending.delete(key); reject(Error('CDP timeout')); }, 8000);
    pending.set(key, m => { clearTimeout(timer); m.error ? reject(Error(JSON.stringify(m.error))) : resolve(m.result); });
    ws.send(JSON.stringify({id: key, method, params}));
  });
  return {call, evaluate: async expression => {
    const r = await call('Runtime.evaluate', {expression, returnByValue: true, awaitPromise: true});
    if (r.exceptionDetails) throw Error(JSON.stringify(r.exceptionDetails)); return r.result.value;
  }};
}
for (const port of [43127, 9222]) {
  const s = netServer(); await new Promise((r, j) => s.once('error', j).listen(port, '127.0.0.1', r)); await new Promise(r => s.close(r));
}
const root = await mkdtemp(join(tmpdir(), 'overlay-desktop-bounds-'));
const exe = resolve(process.argv[2] || 'build/overlay_host.exe');
const py = code => execFileSync('python', ['-c', code], {windowsHide: true, encoding: 'utf8'});
const win = 'import ctypes,time,json\nfrom ctypes import wintypes\nu=ctypes.windll.user32\nu.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))\n';
const pointer = JSON.parse(py(win + 'p=wintypes.POINT();u.GetCursorPos(ctypes.byref(p));print([p.x,p.y])'));
const [ox, oy, width, height] = JSON.parse(py(win + 'print([u.GetSystemMetrics(i) for i in (76,77,78,79)])'));
const clicksFile = join(root, 'underlay-clicks.txt');
await writeFile(clicksFile, '0');
const fixtureFile = join(root, 'underlay.py');
await writeFile(fixtureFile, `import tkinter as tk\nimport pathlib\nroot=tk.Tk()\nroot.title('Overlay bounds underlay')\nroot.overrideredirect(True)\nroot.geometry('${width}x${height}+${ox}+${oy}')\nroot.configure(bg='#16212c')\ncount=0\ndef clicked(e):\n global count\n count+=1\n pathlib.Path(${JSON.stringify(clicksFile)}).write_text(str(count))\nroot.bind('<ButtonPress>',clicked)\nroot.mainloop()\n`);
const fixture = spawn('python', [fixtureFile], {windowsHide: true, stdio: 'ignore'});
const fixtureExit = new Promise(r => fixture.once('exit', r));
const server = createServer((req, res) => { res.setHeader('Content-Type', 'text/html'); res.end(`<!doctype html><style>html,body{margin:0;width:100%;height:100%;background:#c84032}</style><body data-ovl-input="capture"><script>window.clicks=0;window.ups=0;document.addEventListener('click',()=>++clicks);document.addEventListener('mouseup',()=>++ups)</script>`); });
await new Promise(r => server.listen(0, '127.0.0.1', r)); const url = `http://127.0.0.1:${server.address().port}/bounds`;
let child, exited, stderr = '';
async function start() {
  child = spawn(exe, ['--data-dir=' + root], {windowsHide: true, stdio: ['ignore', 'pipe', 'pipe']});
  exited = new Promise(r => child.once('exit', r)); child.stdout.resume(); child.stderr.on('data', b => stderr += b);
  await eventually(() => command('markdown-container.status'), 'host ready');
}
async function stop() {
  for (const ws of sockets) ws.close(); sockets.clear();
  if (!child || child.exitCode !== null) return;
  await command('overlay.shutdown').catch(() => {});
  await Promise.race([exited, delay(8000).then(() => { if (child.exitCode === null) throw Error('shutdown timeout'); })]);
}
const click = (x, y) => py(win + `u.SetCursorPos(${ox + x},${oy + y});time.sleep(.15);u.mouse_event(2,0,0,0,0);time.sleep(.04);u.mouse_event(4,0,0,0,0);time.sleep(.1)`);
const count = async () => Number(await readFile(clicksFile, 'utf8'));
const bounds = [.25, .25, .75, .75];
try {
  await start();
  for (const w of await command('overlay.window.list')) await command('overlay.window.hide', {window: w.window || w.id});
  const inv = await command('overlay.runtime.inventory');
  for (const v of inv.views.filter(v => v.owner === 'overlay_sample_plugin' && v.canHide)) await command('overlay.view.update', {view: v.id, visible: false});
  const output = (await command('overlay.scene.outputs.list')).find(o => o.kind === 'desktop.overlay');
  const page = await command('overlay.page.create', {url, width, height, topmost: true});
  await command('overlay.page.attach', {page: page.page, output: output.id, width, height, x: 0, y: 0, interactive: true, order: 100});
  const ui = await eventually(() => connect('/bounds'), 'fixture page');
  await eventually(() => ui.evaluate('typeof clicks === "number"'), 'fixture script');
  await command('overlay.settings.update', {desktopViewBounds: bounds});
  await delay(400);
  const probes = [[Math.floor(width / 2), Math.floor(height / 2)], [Math.floor(width / 8), Math.floor(height / 2)], [Math.floor(width * .875), Math.floor(height / 2)], [Math.floor(width / 2), Math.floor(height / 8)], [Math.floor(width / 2), Math.floor(height * .875)]];
  const screenshot = resolve('build/desktop-bounds-desktop.png');
  const colors = JSON.parse(execFileSync('powershell', ['-NoProfile', '-Command', `
    Add-Type -AssemblyName System.Drawing
    Add-Type -TypeDefinition 'using System; using System.Runtime.InteropServices; public static class Dpi { [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr v); }'
    [void][Dpi]::SetProcessDpiAwarenessContext([IntPtr](-4))
    $bitmap = [System.Drawing.Bitmap]::new(${width}, ${height})
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.CopyFromScreen(${ox}, ${oy}, 0, 0, $bitmap.Size)
    $bitmap.Save('${screenshot.replaceAll("'", "''")}', [System.Drawing.Imaging.ImageFormat]::Png)
    $points = ConvertFrom-Json '${JSON.stringify(probes)}'
    $colors = @($points | ForEach-Object { $c = $bitmap.GetPixel($_[0], $_[1]); ,@($c.R, $c.G, $c.B) })
    ConvertTo-Json -InputObject $colors -Compress
    $graphics.Dispose(); $bitmap.Dispose()
  `], {windowsHide: true, encoding: 'utf8'}));
  assert.deepEqual(colors[0].slice(0, 3), [200, 64, 50], 'inside renders the View');
  for (const color of colors.slice(1)) assert.deepEqual(color.slice(0, 3), [22, 33, 44], 'outside reveals the real underlying desktop window');
  let before = await count();
  for (const p of probes.slice(1)) click(...p);
  await eventually(async () => await count() === before + 4, 'all four margins pass real clicks through');
  assert.equal(await ui.evaluate('clicks'), 0);
  click(...probes[0]); await eventually(() => ui.evaluate('clicks === 1'), 'inside real click');
  // A drag starting inside must release Win32 capture on crossing the boundary.
  py(win + `u.SetCursorPos(${ox + probes[0][0]},${oy + probes[0][1]});time.sleep(.1);u.mouse_event(2,0,0,0,0);time.sleep(.1);u.SetCursorPos(${ox + probes[1][0]},${oy + probes[1][1]});time.sleep(.2);u.mouse_event(4,0,0,0,0);time.sleep(.15)`);
  before = await count(); click(...probes[1]); await eventually(async () => await count() === before + 1, 'drag leaves no capture in margin');
  console.log('PASS real pixels, four-sided click-through, inside interaction and drag capture release');

  // An auxiliary/topmost surface obeys the same Output scissor.
  const aux = await command('overlay.page.create', {url, width, height, topmost: true});
  await command('overlay.page.attach', {page: aux.page, output: output.id, x: 0, y: 0, width, height, interactive: true, order: 200});
  await command('overlay.scene.view.overlay', {view: aux.view, parent: page.view});
  await delay(300); before = await count(); click(...probes[2]);
  await eventually(async () => await count() === before + 1, 'auxiliary cannot block margin');
  await command('overlay.page.destroy', {page: aux.page});
  await command('overlay.page.destroy', {page: page.page});
  await command('overlay.manager.panel.set', {panel: 'settings'});
  const windows = await command('overlay.window.list'); assert(windows.length);
  await command('overlay.window.show', {window: windows[0].window || windows[0].id});
  const manager = await eventually(() => connect('workspace-manager/'), 'manager UI');
  await eventually(() => manager.evaluate('document.querySelectorAll(".bounds-range input").length === 4'), 'paired sliders');
  const slider = await manager.evaluate('(()=>{const r=document.querySelector("#desktop-bound-0").getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height}})()');
  const y = slider.y + slider.h / 2, x = value => slider.x + 9 + (slider.w - 18) * value;
  await manager.call('Input.dispatchMouseEvent', {type: 'mousePressed', x: x(.25), y, button: 'left', clickCount: 1});
  for (const p of [.22, .18, .12]) await manager.call('Input.dispatchMouseEvent', {type: 'mouseMoved', x: x(p), y, button: 'left', buttons: 1});
  await manager.call('Input.dispatchMouseEvent', {type: 'mouseReleased', x: x(.12), y, button: 'left', clickCount: 1});
  const changed = await eventually(async () => { const b = (await command('overlay.settings.get')).desktopViewBounds; return b[0] > .1 && b[0] < .15 && b; }, 'slider autosaves');
  assert.deepEqual(changed.slice(1), bounds.slice(1));
  const shot = await manager.call('Page.captureScreenshot', {format: 'png'});
  await writeFile(resolve('build/desktop-bounds-settings.png'), Buffer.from(shot.data, 'base64'));
  console.log('PASS two paired Settings sliders, native settings outside clip, drag auto-save');
  for (const invalid of [[.8, 0, .2, 1], [0, .5, 1, .5], [-.1, 0, 1, 1], [0, 0, 1]]) {
    await assert.rejects(command('overlay.settings.update', {desktopViewBounds: invalid}));
  }
  await stop(); await start();
  const restored = (await command('overlay.settings.get')).desktopViewBounds;
  assert.deepEqual(restored, changed);
  const scene = await command('overlay.scene.query');
  assert.deepEqual(scene.outputs.find(o => o.kind === 'desktop.overlay').clip, changed);
  for (const output of scene.outputs.filter(o => o.kind !== 'desktop.overlay')) assert.deepEqual(output.clip, [0, 0, 1, 1]);
  console.log('PASS validation, persistent restart and independent native window bounds');
  await command('overlay.settings.update', {desktopViewBounds: [0, 0, 1, 1]});
} finally {
  await stop().catch(() => { if (child?.exitCode === null) execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], {windowsHide: true, stdio: 'ignore'}); });
  fixture.kill(); await fixtureExit; await new Promise(r => server.close(r));
  py(win + `u.SetCursorPos(${pointer[0]},${pointer[1]})`);
  await writeFile(join(root, 'stderr.log'), stderr); console.log('Test artifacts: ' + root);
}
