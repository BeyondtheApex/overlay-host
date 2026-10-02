import {readFileSync, writeFileSync, mkdirSync, renameSync, copyFileSync, existsSync} from 'node:fs';
import {dirname, join} from 'node:path';

const PLUGIN_ID = 'markdown-container';
const PAGE_URL = `ovl-plugin://${PLUGIN_ID}/index.html`;
const TOOLBAR_URL = `ovl-plugin://${PLUGIN_ID}/toolbar.html`;
const TOOLBAR_HEIGHT = 52;
const clamp = (value, min, max) => Math.min(max, Math.max(min, value));

export async function activate(overlay) {
  const call = (name, args = {}) => overlay.host.call(name, args);
  let page = 0, view = 0, node = 0, toolbarPage = 0, toolbarView = 0, toolbarNode = 0;
  let width = 720, height = 480, visible = false, activeTab = 'main', nextTab = 1, resumeToken = 0, lastError = '';
  const tabs = new Map([['main', {id: 'main', title: 'Main', markdown: '', autoScroll: true, scrollSpeed: 18, scrollPause: 1200}]]);
  let work = Promise.resolve();
  const profile = await call('overlay.profile.list');
  const sessionPath = join(dirname(profile.databasePath), 'plugins', 'data', PLUGIN_ID, 'session.json');
  let savedSession = '', restoreOpen = false;
  if (existsSync(sessionPath)) {
    const session = JSON.parse(readFileSync(sessionPath, 'utf8'));
    if (session.version !== 1 || !Number.isFinite(session.width) || session.width < 1 || session.width > 8192 ||
        !Number.isFinite(session.height) || session.height < 1 || session.height > 8192 ||
        !Number.isInteger(session.nextTab) || session.nextTab < 1 ||
        !Array.isArray(session.tabs) || !session.tabs.length ||
        !session.tabs.every(tab => typeof tab.id === 'string' && typeof tab.markdown === 'string'))
      throw new Error('Invalid Markdown session: ' + sessionPath);
    tabs.clear();
    for (const tab of session.tabs) tabs.set(tab.id, tab);
    activeTab = tabs.has(session.activeTab) ? session.activeTab : tabs.keys().next().value;
    width = session.width; height = session.height;
    nextTab = session.nextTab; visible = session.visible; restoreOpen = session.open;
  }
  const saveSession = () => {
    const text = JSON.stringify({version: 1, open: Boolean(page), visible, width, height, nextTab, activeTab, tabs: publicTabs()}, null, 2);
    if (text === savedSession) return;
    mkdirSync(dirname(sessionPath), {recursive: true});
    writeFileSync(sessionPath + '.tmp', text, {flush: true});
    if (existsSync(sessionPath)) copyFileSync(sessionPath, sessionPath + '.bak');
    renameSync(sessionPath + '.tmp', sessionPath);
    savedSession = text;
  };

  const serial = task => {
    const result = work.then(async () => { const value = await task(); saveSession(); lastError = ''; return value; });
    work = result.catch(error => { lastError = String(error?.message || error); });
    return result;
  };
  const current = () => tabs.get(activeTab) || tabs.values().next().value;
  const publicTabs = () => [...tabs.values()].map(({id, title, markdown, autoScroll, scrollSpeed, scrollPause}) =>
    ({id, title, markdown, autoScroll, scrollSpeed, scrollPause}));
  const state = () => {
    const tab = current();
    return {page, view, toolbarPage, toolbarView, visible, activeTab, tabs: publicTabs(),
      markdown: tab.markdown, autoScroll: tab.autoScroll, scrollSpeed: tab.scrollSpeed,
      scrollPause: tab.scrollPause, width, height, error: lastError};
  };
  const selectTab = id => {
    const key = String(id || '');
    if (!tabs.has(key)) return false;
    activeTab = key;
    return true;
  };
  const ensureTab = (input = {}) => {
    const requested = input.tabId ?? input.tab ?? input.id;
    const id = requested === undefined || requested === null || requested === '' ? `tab-${nextTab++}` : String(requested);
    if (!tabs.has(id)) tabs.set(id, {id, title: String(input.title || id), markdown: '', autoScroll: true, scrollSpeed: 18, scrollPause: 1200});
    if (input.title !== undefined) tabs.get(id).title = String(input.title || id);
    return tabs.get(id);
  };
  const normalise = value => {
    const input = typeof value === 'string' ? {markdown: value} : (value || {});
    if (input.tabId !== undefined || input.tab !== undefined) activeTab = ensureTab(input).id;
    const tab = current();
    if (input.title !== undefined) tab.title = String(input.title || tab.id);
    if (input.markdown !== undefined) tab.markdown = String(input.markdown ?? '');
    if (input.autoScroll !== undefined) tab.autoScroll = Boolean(input.autoScroll);
    if (input.scrollSpeed !== undefined && Number.isFinite(Number(input.scrollSpeed))) tab.scrollSpeed = clamp(Number(input.scrollSpeed), 1, 240);
    if (input.scrollPause !== undefined && Number.isFinite(Number(input.scrollPause))) tab.scrollPause = clamp(Number(input.scrollPause), 0, 30000);
    if (!page && input.width !== undefined && Number.isFinite(Number(input.width))) width = clamp(Math.round(Number(input.width)), 160, 4096);
    if (!page && input.height !== undefined && Number.isFinite(Number(input.height))) height = clamp(Math.round(Number(input.height)), 100, 4096);
    return input;
  };
  const send = () => {
    const tab = current();
    return call('overlay.page.event', {page, method: 'markdown-container.update', payload: {
      tabs: publicTabs(), activeTab, markdown: tab.markdown, autoScroll: tab.autoScroll,
      scrollSpeed: tab.scrollSpeed, scrollPause: tab.scrollPause, resumeToken,
    }});
  };
  const sendToolbar = () => call('overlay.page.event', {page: toolbarPage, method: 'markdown-container.toolbar.update', payload: {
    page, tabs: publicTabs(), activeTab, autoScroll: current().autoScroll, visible,
  }});
  const waitReady = async target => {
    for (let attempt = 0; attempt < 150; ++attempt) {
      const status = await call('overlay.page.status', {page: target});
      if (status.browserCreated && !status.loading) return;
      await new Promise(resolve => setTimeout(resolve, 20));
    }
    throw new Error('markdown container page did not load');
  };
  const ensure = async () => {
    if (page) return;
    const outputs = await call('overlay.scene.outputs.list');
    const output = (outputs || []).find(item => item.kind === 'desktop.overlay');
    if (!output) throw new Error('desktop output is unavailable');
    const created = await call('overlay.page.create', {url: PAGE_URL, width, height, topmost: true});
    page = created.page; view = created.view; node = created.node;
    try {
      const x = Math.max(0, Math.round((output.width - width) / 2));
      const y = Math.max(0, Math.round((output.height - height) / 2));
      await call('overlay.page.attach', {page, output: output.id, x, y, width, height, z: 100, order: 2147483000, interactive: true});
      const restored = await call('overlay.view.state.bind', {view, key: 'container'});
      visible = restored.visible;
      // Build the owner-relative toolbar using the restored content dimensions.
      width = Math.round(Math.hypot(...restored.transform.slice(0, 3)));
      height = Math.round(Math.hypot(...restored.transform.slice(4, 7)));
      await waitReady(page);
      const toolbar = await call('overlay.page.create', {url: TOOLBAR_URL, width, height: TOOLBAR_HEIGHT, topmost: true});
      toolbarPage = toolbar.page; toolbarView = toolbar.view;
      await call('overlay.page.attach', {page: toolbarPage, output: output.id, x, y, width, height: TOOLBAR_HEIGHT,
        z: 101, order: 2147483001, interactive: true});
      await call('overlay.scene.view.overlay', {view: toolbarView, parent: view});
      // An ordinary scene child follows all host transforms without polling
      // or adding Markdown-specific geometry code to the host.
      toolbarNode = (await call('overlay.scene.node.create', {parent: node, name: 'markdown-toolbar'})).id;
      await call('overlay.scene.node.update', {id: toolbarNode, position: [0, .5 + TOOLBAR_HEIGHT / height / 2, 0],
        scale: [1, TOOLBAR_HEIGHT / height, 1]});
      await call('overlay.scene.view.bind', {view: toolbarView, node: toolbarNode, surface: toolbar.surface});
      await waitReady(toolbarPage);
    } catch (error) {
      if (toolbarPage) await call('overlay.page.destroy', {page: toolbarPage}).catch(() => {});
      if (page) await call('overlay.page.destroy', {page}).catch(() => {});
      page = view = node = toolbarPage = toolbarView = toolbarNode = 0; visible = false;
      throw error;
    }
  };
  const updatePage = async input => { normalise(input); await ensure(); await send(); await sendToolbar(); return state(); };
  const home = async () => {
    if ((await call('overlay.page.status', {page})).url !== PAGE_URL)
      await call('overlay.page.navigate', {page, url: PAGE_URL});
  };
  // Every new document requests its state after subscribing. This also restores
  // content after reload/back, when the previous React document is gone.
  overlay.commands.register('markdown-container.ready', 'Restore a container document', input => {
    void serial(async () => { if (input?.toolbar) await sendToolbar(); else await send(); }); return true;
  });

  overlay.commands.register('markdown-container.show', 'Show the Markdown container', input => {
    normalise(input); visible = true;
    void serial(async () => { await updatePage({}); visible = true; await call('overlay.view.update', {view, visible: true}); await sendToolbar(); });
    return state();
  });
  overlay.commands.register('markdown-container.update', 'Update Markdown container content and settings', input => {
    const wasCreated = Boolean(page); normalise(input); if (!wasCreated) visible = true; void serial(() => updatePage({})); return state();
  });
  overlay.commands.register('markdown-container.tab.create', 'Create an independent Markdown tab', input => {
    const previous = activeTab, tab = ensureTab(input || {});
    activeTab = tab.id; normalise(input);
    if (input?.activate === false) activeTab = previous;
    if (!page) visible = true; void serial(() => updatePage({})); return state();
  });
  overlay.commands.register('markdown-container.tab.update', 'Update one Markdown tab', input => {
    const previous = activeTab;
    const tab = ensureTab(input || {}); activeTab = tab.id; normalise(input);
    if (input?.activate !== true) activeTab = previous;
    if (!page) visible = true; void serial(() => updatePage({})); return state();
  });
  overlay.commands.register('markdown-container.tab.select', 'Select a Markdown tab', input => {
    if (!selectTab(input?.tabId ?? input?.tab ?? input)) return state();
    void serial(async () => { await ensure(); await home(); await send(); await sendToolbar(); }); return state();
  });
  overlay.commands.register('markdown-container.tab.close', 'Close a Markdown tab', input => {
    const id = String((input?.tabId ?? input?.tab ?? input) || '');
    if (tabs.size > 1 && tabs.delete(id)) { if (activeTab === id) activeTab = tabs.keys().next().value; void serial(async () => { await send(); await sendToolbar(); }); }
    return state();
  });
  overlay.commands.register('markdown-container.tab.list', 'List Markdown tabs', () => ({tabs: publicTabs(), activeTab}));
  overlay.commands.register('markdown-container.hide', 'Hide the Markdown container', () => {
    visible = false; void serial(async () => { if (view) await call('overlay.view.update', {view, visible: false}); if (toolbarPage) await sendToolbar(); }); return state();
  });
  overlay.commands.register('markdown-container.autoscroll', 'Enable or disable Markdown auto-scroll', input => { normalise(typeof input === 'boolean' ? {autoScroll: input} : input); if (page) void serial(async () => { await send(); await sendToolbar(); }); return state(); });
  overlay.commands.register('markdown-container.resume', 'Resume Markdown auto-scroll', input => { normalise(input); current().autoScroll = true; ++resumeToken; if (page) void serial(async () => { await send(); await sendToolbar(); }); return state(); });
  const navigation = (name, options = {}) => { if (!page) return false; void serial(async () => { await call(name, {page, ...options}); await sendToolbar(); }); return true; };
  overlay.commands.register('markdown-container.back', 'Go back in the Markdown Page', () => { navigation('overlay.page.back'); return state(); });
  overlay.commands.register('markdown-container.forward', 'Go forward in the Markdown Page', () => { navigation('overlay.page.forward'); return state(); });
  overlay.commands.register('markdown-container.reload', 'Reload the Markdown Page', () => { navigation('overlay.page.reload'); return state(); });
  overlay.commands.register('markdown-container.home', 'Return to Markdown content', () => { if (page) void serial(async () => { await home(); await send(); }); return state(); });
  overlay.commands.register('markdown-container.destroy', 'Destroy the Markdown container Pages', () => {
    visible = false; void serial(async () => { if (toolbarPage) await call('overlay.page.destroy', {page: toolbarPage}).catch(() => {}); if (page) await call('overlay.page.destroy', {page}).catch(() => {}); page = view = node = toolbarPage = toolbarView = toolbarNode = 0; }); return state();
  });
  overlay.commands.register('markdown-container.status', 'Inspect Markdown container state', () => state());
  if (restoreOpen) void serial(() => updatePage({}));
}
