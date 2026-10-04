// Run with a live overlay_host and its CEF DevTools endpoint on port 9222.
// This exercises the actual manager Page -> CEF bridge -> host command path.
import assert from 'node:assert/strict';

const pages = await (await fetch('http://127.0.0.1:9222/json')).json();
const manager = pages.find(page => page.type === 'page' && page.title === 'Overlay Manager');
assert(manager, 'Overlay Manager page is not running');
const socket = new WebSocket(manager.webSocketDebuggerUrl);
await new Promise((resolve, reject) => {
  socket.addEventListener('open', resolve, {once: true});
  socket.addEventListener('error', reject, {once: true});
});

let nextId = 1;
const pending = new Map();
socket.addEventListener('message', event => {
  const message = JSON.parse(event.data);
  if (!message.id || !pending.has(message.id)) return;
  const {resolve, reject} = pending.get(message.id);
  pending.delete(message.id);
  message.error ? reject(new Error(message.error.message)) : resolve(message.result);
});

async function evaluate(expression) {
  const id = nextId++;
  const response = new Promise((resolve, reject) => pending.set(id, {resolve, reject}));
  socket.send(JSON.stringify({id, method: 'Runtime.evaluate',
    params: {expression, awaitPromise: true, returnByValue: true}}));
  const result = await response;
  if (result.exceptionDetails) throw new Error(result.exceptionDetails.text);
  return result.result.value;
}

const call = (command, argumentsJson = {}) => evaluate(
  `window.overlay.host.call(${JSON.stringify(command)}, ${JSON.stringify(argumentsJson)})`);

let originalPanel;
let originalEnabled;
let originalFocus;
let temporaryTab;
let pluginView;
try {
  originalPanel = (await call('overlay.manager.panel.get')).panel;
  originalEnabled = await call('overlay.enabled.get');
  originalFocus = await call('overlay.focus.get');
  const catalog = await call('overlay.commands.list');
  const names = new Set(catalog.map(command => command.name));
  for (const name of ['overlay.hotkey.list', 'overlay.enabled.set', 'overlay.focus.get',
    'fyde_rhythm.mode.switch', 'overlay.tab.move', 'overlay.tab.archive',
    'overlay.tab.cycle', 'overlay.workspace.cycle', 'overlay.page.reload'])
    assert(names.has(name), `missing command ${name}`);
  const shortcuts = await call('overlay.hotkey.list');
  assert.equal(shortcuts.bindings.find(binding => binding.id === 'host.view.hide.ctrl-w')?.context, 'focus',
    'hide-focused-View must not capture Ctrl+W outside Overlay');
  assert(shortcuts.bindings.length >= 1, 'host published no plugin defaults');
  const hostFocus = shortcuts.bindings.find(binding => binding.id === 'view-switcher.alt');
  const hostToggle = shortcuts.bindings.find(binding => binding.id === 'host.overlay.toggle.ctrl-tab');
  assert(hostFocus && hostFocus.key === 83 && hostFocus.modifiers === 4 && hostFocus.holdModifiers === 4 &&
    hostFocus.command === 'view-switcher.active', 'missing Alt+S focus default');
  assert(!shortcuts.bindings.some(binding => binding.key === 9 && binding.modifiers === 4), 'Alt+Tab must remain unbound');
  const editor = shortcuts.bindings.find(binding => binding.id === 'view-editor.open');
  assert(editor && editor.key === 82 && editor.modifiers === 3, 'missing Ctrl+Shift+R editor default');
  assert(hostToggle && hostToggle.key === 9 && hostToggle.modifiers === 2 &&
    hostToggle.mode === 'toggle' && hostToggle.command === 'overlay.enabled.set',
    'missing Ctrl+Tab Overlay toggle default');
  assert.equal(await call('overlay.enabled.set', false), false);
  assert.equal(await call('overlay.enabled.get'), false);
  assert.equal((await call('overlay.input.status')).desktopCaptureEnabled, false);
  assert.equal(await call('overlay.enabled.set', true), true);
  assert.equal(await call('overlay.enabled.get'), true);
  const started = await call('overlay.command.sequence.run', {steps: [
    {command: 'overlay.enabled.get', saveAs: 'before'},
    {command: 'overlay.enabled.set', args: false},
    {command: 'overlay.enabled.set', args: {$result: 'before'}},
  ]});
  assert(started.operation > 0, 'sequence did not return an operation');
  let finished;
  for (let attempt = 0; attempt < 100; attempt++) {
    finished = await call('overlay.operation.query', {id: started.operation});
    if (!['pending', 'running'].includes(finished.state)) break;
    await new Promise(resolve => setTimeout(resolve, 30));
  }
  assert.equal(finished.state, 'succeeded', finished.error);
  assert.equal(finished.progress.step, 3);
  assert.equal(JSON.parse(finished.result).completed.length, 3);
  assert.equal(await call('overlay.enabled.get'), true);
  await call('overlay.manager.panel.set', {panel: 'shortcuts'});
  await new Promise(resolve => setTimeout(resolve, 300));
  const rendered = await evaluate(`({shown: !!document.querySelector('.shortcuts-page'),
    text: document.querySelector('.shortcuts-page')?.textContent || ''})`);
  assert(rendered.shown && rendered.text.includes('Host configuration'),
    'shortcut configuration page did not render host data');
  const inventory = await call('overlay.runtime.inventory');
  pluginView = inventory.views.find(view => view.category === 'plugin' && view.canFocus);
  assert(pluginView, 'expected a user-focusable plugin View');
  await call('overlay.focus.set', {view: pluginView.id});
  assert.equal((await call('overlay.focus.get')).view, pluginView.id);
  await call('overlay.view.update', {view: pluginView.id, visible: false});
  await new Promise(resolve => setTimeout(resolve, 100));
  assert.equal(await call('overlay.focus.get'), null, 'hiding a View must clear its focus');
  await call('overlay.view.update', {view: pluginView.id, visible: true});
  assert((await call('overlay.runtime.inventory')).views.find(view => view.id === pluginView.id).canFocus);
  const workspace = (await call('overlay.workspace.list'))[0].id;
  const created = await call('overlay.tab.create', {workspace, url: 'about:blank', width: 480, height: 320});
  temporaryTab = created.tab;
  assert((await call('overlay.runtime.inventory')).pages.some(page => page.id === created.page));
  await call('overlay.tab.archive', {tab: temporaryTab});
  assert(!(await call('overlay.runtime.inventory')).pages.some(page => page.id === created.page),
    'archiving a Tab must release its Page');
  assert((await call('overlay.archive.list')).some(tab => tab.id === temporaryTab));
  await call('overlay.archive.restore', {tab: temporaryTab});
  await call('overlay.tab.close', {tab: temporaryTab});
  temporaryTab = undefined;
  console.log(`PASS CEF manager: ${catalog.length} commands, ${shortcuts.bindings.length} bindings, bool false/true, ordered operation, focus, View visibility, Tab archive, shortcuts page`);
} finally {
  if (temporaryTab) await call('overlay.tab.close', {tab: temporaryTab}).catch(() => {});
  if (pluginView) await call('overlay.view.update', {view: pluginView.id, visible: true}).catch(() => {});
  if (originalFocus?.view) await call('overlay.focus.set', {view: originalFocus.view}).catch(() => {});
  else await call('overlay.focus.clear').catch(() => {});
  if (originalEnabled !== undefined) await call('overlay.enabled.set', originalEnabled);
  if (originalPanel) await call('overlay.manager.panel.set', {panel: originalPanel});
  socket.close();
}
