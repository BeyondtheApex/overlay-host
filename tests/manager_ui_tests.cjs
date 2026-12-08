const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {test} = require('node:test');

const script = name => fs.readFileSync(path.join(__dirname, '../plugins/workspace_manager', name), 'utf8');
const h = (type, props, ...children) => ({type, props: props || {}, children: children.flat(Infinity).filter(Boolean)});

function resources() {
  const context = {window: {}, React: {createElement: h}};
  vm.runInNewContext(script('manager_resources.js'), context);
  return context.window.OverlayManagerResources;
}

test('desktop bounds has paired sliders and drafts changes until the header saves', () => {
  const context = {window: {OverlayManagerResources: {}, OverlayManagerHotkeys: {}}, React: {createElement: h}};
  vm.runInNewContext(script('manager_views.js'), context);
  let settings = {desktopViewBounds: [.1, .2, .9, .8]};
  const controller = {panel: 'settings', settings, profiles: {profiles: []}, profileForm: {},
    setSettings: next => { settings = next; }};
  const app = context.window.OverlayManagerViews.AppView({controller});
  const pageNode = app.children.find(v => v.type?.name === 'SettingsPage');
  const page = pageNode.type(pageNode.props);
  const boundsNode = page.children.find(v => v.type?.name === 'DesktopBounds');
  const bounds = boundsNode.type(boundsNode.props);
  const all = node => [node, ...node.children.flatMap(v => typeof v === 'object' ? all(v) : [])];
  const sliders = all(bounds).filter(v => v.type === 'input' && v.props.type === 'range');
  assert.equal(sliders.length, 4);
  sliders[0].props.onChange({target: {value: 99}});
  assert.equal(settings.desktopViewBounds[0], .89);
  assert(sliders.every(v => !v.props.onPointerUp && !v.props.onKeyUp && !v.props.onBlur));
  sliders[3].props.onChange({target: {value: 65}});
  assert.equal(settings.desktopViewBounds[3], .65);
  all(bounds).find(v => v.props?.id === 'desktop-bounds-reset').props.onClick();
  assert.equal(JSON.stringify(settings.desktopViewBounds), '[0,0,1,1]');
});

test('Settings has one header save for opacity and other fields; reset only edits the draft', () => {
  const context = {window: {OverlayManagerResources: {}, OverlayManagerHotkeys: {}}, React: {createElement: h}};
  vm.runInNewContext(script('manager_views.js'), context);
  const commits = [];
  const controller = {panel: 'settings', settings: {}, profiles: {profiles: []}, profileForm: {},
    setSettings: next => { controller.settings = next; }, saveSettings: () => commits.push({...controller.settings})};
  const all = node => [node, ...node.children.flatMap(v => typeof v === 'object' ? all(v) : [])];
  const render = () => {
    const app = context.window.OverlayManagerViews.AppView({controller});
    const page = app.children.find(v => v.type?.name === 'SettingsPage');
    return all(page.type(page.props));
  };
  const control = id => render().find(v => v.props.id === id);
  assert.equal(render().filter(v => v.type === 'button' && v.props.onClick === controller.saveSettings).length, 1);
  const header = render().find(v => v.type === 'header');
  assert(all(header).some(v => v.props.id === 'settings-save'));
  assert(!control('global-opacity-save'));
  assert.equal(control('global-opacity').props.value, 100);
  control('global-opacity').props.onChange({target: {value: '45'}});
  assert.equal(controller.settings.globalOpacity, .45);
  assert.equal(commits.length, 0);
  control('max-frame-rate').props.onChange({target: {value: '90'}});
  assert.equal(control('shared-keyboard-input').props.checked, false);
  control('shared-keyboard-input').props.onChange({target: {checked: true}});
  assert.equal(control('shared-keyboard-input').props.checked, true);
  assert.equal(control('shared-mouse-input').props.checked, false);
  control('shared-mouse-input').props.onChange({target: {checked: true}});
  assert.equal(control('shared-keyboard-input').props.checked, true);
  control('shared-keyboard-input').props.onChange({target: {checked: false}});
  assert.equal(control('shared-mouse-input').props.checked, true);
  assert.equal(commits.length, 0);
  control('settings-save').props.onClick();
  assert.deepEqual(commits, [{globalOpacity: .45, maxFrameRate: '90', sharedInput: false, sharedMouseInput: true}]);
  control('global-opacity').props.onChange({target: {value: '0'}});
  assert.equal(control('global-opacity').props.value, 0);
  control('settings-save').props.onClick();
  assert.equal(commits.at(-1).globalOpacity, 0);
  control('global-opacity-reset').props.onClick();
  assert.equal(commits.length, 2);
  assert.equal(controller.settings.globalOpacity, 1);
  controller.settingsSaving = true;
  assert.equal(control('settings-save').props.disabled, true);
  controller.error = 'save failed';
  assert(all(render().find(v => v.type === 'header')).some(v => v.props.role === 'alert' && v.children.includes('save failed')));
});

test('one settings request includes bounds, opacity and general fields; failure retains the draft', async () => {
  const states = []; let index = 0;
  const context = {window: {}, React: {
    useState: initial => {
      const slot = index++;
      if (!(slot in states)) states[slot] = initial;
      return [states[slot], value => { states[slot] = typeof value === 'function' ? value(states[slot]) : value; }];
    }, useCallback: fn => fn, useMemo: fn => fn(), useEffect: () => {}
  }};
  vm.runInNewContext(script('manager_controller.js'), context);
  const calls = []; let fail = false;
  const api = {updateSettings: async value => {
    calls.push(JSON.parse(JSON.stringify(value)));
    if (fail) throw Error('settings write failed');
    return value;
  }};
  const render = () => { index = 0; return context.window.OverlayManagerController.useManagerController(api); };
  let controller = render();
  controller.setSettings({...controller.settings, globalOpacity: 0, maxFrameRate: '90',
    desktopViewBounds: [.1, .2, .9, .8], excludeFromCapture: true, sharedInput: false, sharedMouseInput: true, tabIdleMinutes: '45'});
  controller = render();
  await controller.saveSettings();
  assert.equal(calls.length, 1);
  assert.equal(calls[0].globalOpacity, 0);
  assert.equal(calls[0].maxFrameRate, 90);
  assert.equal(calls[0].tabIdleMinutes, 45);
  assert.equal(calls[0].excludeFromCapture, true);
  assert.equal(calls[0].sharedInput, false);
  assert.equal(calls[0].sharedMouseInput, true);
  assert.deepEqual(calls[0].desktopViewBounds, [.1, .2, .9, .8]);
  fail = true;
  controller = render();
  controller.setSettings({...controller.settings, globalOpacity: .6, sharedInput: true, sharedMouseInput: false});
  await render().saveSettings();
  controller = render();
  assert.equal(controller.settings.globalOpacity, .6);
  assert.equal(controller.settings.sharedInput, true);
  assert.equal(controller.settings.sharedMouseInput, false);
  assert.equal(controller.settingsSaving, false);
  assert.equal(controller.error, 'settings write failed');
  controller.setSettings({...controller.settings, globalOpacity: 2});
  await render().saveSettings();
  assert.equal(calls.length, 2);
  assert.match(render().error, /opacity/);
});

test('Runtime groups multiple live Pages under one owner and retains zero-Page services', () => {
  const controller = {panel: 'runtime', error: '', inventory: {
    pages: [
      {id: 11, owner: 'fixture-plugin', category: 'plugin', runtime: 'running', url: 'ovl-plugin://fixture-plugin/a', viewIds: [31], presentation: {}},
      {id: 12, owner: 'fixture-plugin', category: 'plugin', runtime: 'running', url: 'ovl-plugin://fixture-plugin/b', viewIds: [], presentation: {}},
      {id: 13, owner: '', category: 'independent', runtime: 'running', url: 'about:blank', viewIds: [], presentation: {}, canClose: true}
    ],
    views: [], runtimes: [
      {id: 'fixture-plugin', kind: 'native-plugin', state: 'running', pages: [11, 12], views: [31]},
      {id: 4, name: 'worker', kind: 'local-process', state: 'running', pages: [], views: []}
    ]
  }};
  const panel = resources().RuntimePage({controller});
  const list = panel.children.find(item => item.props.className === 'resource-list');
  const owners = list.children.filter(item => item.props.className === 'resource-owner');
  assert.equal(owners.length, 2);
  assert.equal(owners[0].children.filter(item => item.type.name === 'PageRow').length, 2);
  assert.equal(owners[1].children.filter(item => item.type.name === 'PageRow').length, 0);
  assert(list.children.some(item => item.type.name === 'PageRow' && item.props.page.id === 13));
});

test('a stopped local service exposes a real restart action', () => {
  const calls = [];
  const controller = {panel: 'runtime', error: '', inventory: {
    pages: [], views: [], runtimes: [{id: 9, name: 'worker', kind: 'local-process', state: 'stopped',
      pages: [], views: [], startCommand: 'overlay.service.restart'}]
  }, restartRuntime: item => calls.push(item.id)};
  const panel = resources().RuntimePage({controller});
  const history = panel.children.find(item => item.props.className === 'resource-list').children
    .find(item => item.props.className === 'resource-history');
  const stopped = history.children.find(item => item.props.className === 'resource-stopped');
  const button = stopped.children.find(item => item.type === 'button');
  assert.equal(button.children[0], 'Restart service');
  button.props.onClick();
  assert.deepEqual(calls, [9]);
});

test('Scene offers only supported actions, including restoring a hidden plugin View', () => {
  const calls = [];
  const controller = {
    panel: 'scene', error: '', inventory: {
      pages: [{id: 7, owner: 'fixture-plugin', category: 'plugin', url: 'ovl-plugin://fixture-plugin/page'}],
      views: [
        {id: 102, page: 7, owner: 'fixture-plugin', category: 'plugin', surface: 1, node: 2,
          outputKind: '', visible: false, automatic: false, opacity: 1, interactive: true,
          canHide: true, canTransform: true, canSetOpacity: true, transform: [10,0,0,0,0,20,0,0,0,0,1,0,0,0,0,1]},
        {id: 103, page: 7, owner: 'fixture-plugin', category: 'plugin', surface: 1, node: 3,
          outputKind: 'desktop.overlay', visible: true, automatic: true, opacity: 1, interactive: true,
          canHide: false, canTransform: false, canSetOpacity: true, transform: []}
      ]
    },
    updatePluginPage: (...args) => calls.push(['plugin', ...args]),
    updateResourceOpacity: (...args) => calls.push(['opacity', ...args]),
    updateResourceTransform: (...args) => calls.push(['transform', ...args])
  };
  const panel = resources().ScenePage({controller});
  const group = panel.children.find(item => item.props.className === 'resource-view-group');
  const rows = group.children.filter(item => item.type.name === 'ViewRow').map(item => item.type(item.props));
  const hiddenActions = rows[0].children[0].children[1].children;
  assert.equal(hiddenActions[0].children[0], 'Show View');
  hiddenActions[0].props.onClick();
  assert.equal(calls[0][0], 'plugin');
  assert.equal(calls[0][1], 7);
  assert.equal(calls[0][2].policy, 'shown');
  assert(rows[0].children.some(item => item.props.className === 'resource-placement'));
  assert(!rows[1].children.some(item => item.props.className === 'resource-placement'));
  assert(!rows[1].children[0].children[1].children.some(item => item.type === 'button'));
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
