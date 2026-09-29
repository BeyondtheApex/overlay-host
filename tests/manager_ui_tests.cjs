const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {test} = require('node:test');

const script = name => fs.readFileSync(path.join(__dirname, '../plugins/workspace_manager', name), 'utf8');
const h = (type, props, ...children) => ({type, props: props || {}, children: children.flat(Infinity).filter(Boolean)});

function sceneRows(controller) {
  const context = {window: {}, React: {createElement: h}};
  vm.runInNewContext(script('manager_views.js'), context);
  const app = context.window.OverlayManagerViews.AppView({controller});
  const scene = app.children.find(item => item.type.name === 'ScenePage');
  const rows = scene.type(scene.props).children[1].children;
  return rows.map(item => ({key: item.props.key, ...item.type(item.props)}));
}

test('scene actions use tab identity and persistence even when a tab has a Page ID', () => {
  const calls = [];
  const controller = {
    panel: 'scene',
    workspaces: [{tabs: [{id: 7, page: 42, view: 101, title: 'Browser', pinned: true, visible: true}]}],
    pluginPages: [{page: 7, owner: 'sample', view: 102, visible: true}, {page: 99, owner: 'workspace-manager'}],
    updatePlacement: (...args) => calls.push(['placement', ...args]),
    updatePluginPage: (...args) => calls.push(['plugin', ...args]),
    updateView: (...args) => calls.push(['view', ...args]),
    pinTab: (...args) => calls.push(['pin', ...args])
  };
  const [tab, plugin] = sceneRows(controller);
  assert.equal(sceneRows(controller).length, 2, 'manager chrome must not appear as an editable scene page');
  assert.notEqual(tab.key, plugin.key, 'tab IDs and Page IDs are independent namespaces');
  const apply = row => row.children.find(item => item.type === 'button' && item.children[0] === 'Apply');
  const event = {currentTarget: {closest: () => ({querySelectorAll: () =>
    [120, 230, 100, 10, 20, 30, 948, 672, 1].map(value => ({value: String(value)}))})}};
  apply(tab).props.onClick(event);
  assert.equal(calls[0][0], 'placement');
  assert.equal(calls[0][1], 7);
  assert.deepEqual(Array.from(calls[0][2].position), [120, 230, 100]);
  tab.children.at(-1).props.onClick();
  assert.deepEqual(calls[1], ['pin', 7, false]);
  const opacity = tab.children.find(item => item.props.className === 'placement-opacity').children[1];
  opacity.props.onChange({target: {value: '0.5'}});
  assert.equal(calls[2][0], 'view');
  assert.equal(calls[2][1], 101);
  assert.equal(calls[2][2].opacity, 0.5);
  apply(plugin).props.onClick(event);
  assert.equal(calls[3][0], 'plugin');
  assert.equal(calls[3][1], 7);
  assert.equal(calls[3][2].matrix[12], 120);
});

test('presenting a tab fits its viewport to the current manager size', async () => {
  const calls = [];
  let nextNode = 1;
  const window = {innerWidth: 1200, innerHeight: 760, overlay: {host: {call: async (name, args) => {
    calls.push({name, args});
    if (name === 'overlay.page.consumer.create') return {node: nextNode++};
    return {};
  }}}};
  const context = {window, location: {search: '?window=12'}, URLSearchParams};
  vm.runInNewContext(script('manager_api.js'), context);
  const api = window.OverlayManagerApi.create();
  await api.showPage(42);
  assert.equal(calls[0].name, 'overlay.page.resize');
  assert.equal(calls[0].args.width, 948);
  window.innerWidth = 800;
  window.innerHeight = 600;
  await api.showPage(43);
  const resize = calls.find(item => item.name === 'overlay.page.resize' && item.args.page === 43);
  assert.equal(resize.args.width, 548);
  assert.equal(resize.args.height, 512);
  const consumer = calls.find(item => item.name === 'overlay.page.consumer.create' && item.args.page === 43);
  assert.equal(consumer.args.width, 548);
  assert.equal(consumer.args.height, 512);
  assert(!calls.some(item => item.name === 'overlay.page.attach'), 'the primary pinned View must stay independent');
});

test('a tab switch during an asynchronous resize never presents the old tab', async () => {
  const calls = [];
  let releaseResize;
  const blockedResize = new Promise(resolve => { releaseResize = resolve; });
  let resizing;
  const resizeStarted = new Promise(resolve => { resizing = resolve; });
  const window = {innerWidth: 1200, innerHeight: 760, overlay: {host: {call: async (name, args) => {
    calls.push({name, args});
    if (name === 'overlay.page.resize' && args.page === 1) {
      resizing();
      await blockedResize;
    }
    return name === 'overlay.page.consumer.create' ? {node: 100} : {};
  }}}};
  vm.runInNewContext(script('manager_api.js'), {window, location: {search: '?window=12'}, URLSearchParams});
  const api = window.OverlayManagerApi.create();
  const first = api.showPage(1);
  await resizeStarted;
  const second = api.showPage(2);
  releaseResize();
  await Promise.all([first, second]);
  const presented = calls.filter(item => item.name === 'overlay.page.consumer.create').map(item => item.args.page);
  assert.deepEqual(presented, [2]);
});

test('plugin management sends the selected package scope', async () => {
  const calls = [];
  const window = {overlay: {host: {call: async (name, args) => {
    calls.push({name, args});
    return [];
  }}}};
  vm.runInNewContext(script('manager_api.js'), {window, location: {search: ''}, URLSearchParams});
  const api = window.OverlayManagerApi.create();
  const item = {id: 'example', version: '1', scope: 'profile', enabled: true, active: true};
  await api.togglePackage(item);
  await api.disablePackage(item);
  await api.removePackage(item);
  await api.installPackage({source: 'example', id: 'example', version: '1', kind: 'script', scope: 'profile'}, false);
  assert.deepEqual(calls.map(({name, args}) => [name, args.scope]), [
    ['overlay.package.stop', 'profile'], ['overlay.package.disable', 'profile'],
    ['overlay.package.remove', 'profile'], ['overlay.package.install', 'profile']
  ]);
});
