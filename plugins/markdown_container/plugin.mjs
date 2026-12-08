import {readFileSync, writeFileSync, mkdirSync, renameSync, copyFileSync, existsSync} from 'node:fs';
import {dirname, join} from 'node:path';

const PLUGIN_ID = 'markdown-container';
const PAGE_URL = `ovl-plugin://${PLUGIN_ID}/index.html`;
const TOOLBAR_URL = `ovl-plugin://${PLUGIN_ID}/toolbar.html`;
const TOOLBAR_HEIGHT = 52;
const clamp = (value, min, max) => Math.min(max, Math.max(min, value));

// These contracts belong to the plugin and travel with its registrations.
const noArguments = {type: 'object', properties: {}, additionalProperties: false};
const contentOptions = {
  type: 'object',
  properties: {
    tab: {type: 'string', description: 'Tab identifier; alias of tabId.'},
    tabId: {type: 'string', description: 'Tab to select or update; created if absent.'},
    id: {type: 'string', description: 'Identifier accepted when creating or updating a tab.'},
    title: {type: 'string', description: 'Display title for the target tab.'},
    markdown: {type: 'string', description: 'Complete Markdown for the target tab, or for blockId when supplied.'},
    blockId: {type: 'string', minLength: 1, maxLength: 256, description: 'Update this named Markdown block in place; a new ID appends a block. Omit to replace the whole document.'},
    autoScroll: {type: 'boolean', description: 'Whether the content scrolls automatically.'},
    scrollSpeed: {type: 'number', description: 'Automatic scrolling speed in pixels per second; clamped to 1–240.'},
    scrollPause: {type: 'number', description: 'Pause at the bottom before scrolling restarts from the top, in milliseconds; clamped to 0–30000.'},
    width: {type: 'number', description: 'Initial content width in pixels; only applied before Page creation, clamped to 160–4096.'},
    height: {type: 'number', description: 'Initial content height in pixels; only applied before Page creation, clamped to 100–4096.'},
    controls: {type:'array',description:'Generic lifecycle action groups supplied by the caller.',items:{type:'object',description:'Public action descriptor resolved before submission.',additionalProperties:true}},
    interaction: {type: ['object','null'], description: 'Public generic action descriptor; resolved through command-templates before submission.', additionalProperties: true},
    status: {type:'string',description:'Caller-provided lifecycle label; displayed without reparsing Markdown.'},
    error: {type:'string',description:'Caller-provided error diagnostic, empty to clear.'},
    activate: {type: 'boolean', description: 'Select the target after tab.create (default true) or tab.update (default false).'},
  },
  additionalProperties: false,
};
const contentInput = {anyOf: [contentOptions, {type: 'string', description: 'Markdown text for the current tab.'}]};
const tabInput = {anyOf: [
  {type: 'object', properties: {
    tab: {type: 'string', description: 'Target tab identifier; alias of tabId.'},
    tabId: {type: 'string', description: 'Target tab identifier.'},
  }, additionalProperties: false},
  {type: 'string', description: 'Target tab identifier.'},
]};

// Result contracts are declared by this plugin alongside its input contracts.
const commandResults = {
  "state": {
    "type": "object",
    "properties": {
      "page": {
        "type": "integer",
        "description": "page host identifier; zero means the resource has not been created.",
        "minimum": 0
      },
      "view": {
        "type": "integer",
        "description": "view host identifier; zero means the resource has not been created.",
        "minimum": 0
      },
      "toolbarPage": {
        "type": "integer",
        "description": "Toolbar Page ID.",
        "minimum": 0
      },
      "toolbarView": {
        "type": "integer",
        "description": "Toolbar View ID.",
        "minimum": 0
      },
      "visible": {
        "type": "boolean",
        "description": "Requested visibility."
      },
      "activeTab": {
        "type": "string",
        "description": "Selected Markdown tab ID."
      },
      "tabs": {
        "type": "array",
        "description": "All Markdown tabs.",
        "items": {
          "type": "object",
          "properties": {
            "id": {
              "type": "string",
              "description": "Markdown tab identifier."
            },
            "title": {
              "type": "string",
              "description": "Display title."
            },
            "markdown": {
              "type": "string",
              "description": "Complete Markdown content."
            },
            "autoScroll": {
              "type": "boolean",
              "description": "Automatic scrolling enabled."
            },
            "scrollSpeed": {
              "type": "number",
              "description": "Scrolling speed in pixels per second."
            },
            "scrollPause": {
              "type": "number",
              "description": "Bottom pause in milliseconds."
            }
          },
          "required": [
            "id",
            "title",
            "markdown",
            "autoScroll",
            "scrollSpeed",
            "scrollPause"
          ],
          "additionalProperties": false
        }
      },
      "markdown": {
        "type": "string",
        "description": "Selected tab content."
      },
      "autoScroll": {
        "type": "boolean",
        "description": "Selected tab automatic scrolling."
      },
      "scrollSpeed": {
        "type": "number",
        "description": "Selected tab pixels per second."
      },
      "scrollPause": {
        "type": "number",
        "description": "Selected tab bottom pause in milliseconds."
      },
      "width": {
        "type": "number",
        "description": "Content viewport width in pixels."
      },
      "height": {
        "type": "number",
        "description": "Content viewport height in pixels."
      },
      "error": {
        "type": "string",
        "description": "Latest asynchronous error, empty on success."
      }
    },
    "required": [
      "page",
      "view",
      "toolbarPage",
      "toolbarView",
      "visible",
      "activeTab",
      "tabs",
      "markdown",
      "autoScroll",
      "scrollSpeed",
      "scrollPause",
      "width",
      "height",
      "error"
    ],
    "additionalProperties": false
  },
  "ready": {
    "type": "boolean",
    "description": "Boolean result of the requested action; inspect status for asynchronous errors."
  },
  "tabs": {
    "type": "object",
    "properties": {
      "tabs": {
        "type": "array",
        "description": "All Markdown tabs.",
        "items": {
          "type": "object",
          "properties": {
            "id": {
              "type": "string",
              "description": "Markdown tab identifier."
            },
            "title": {
              "type": "string",
              "description": "Display title."
            },
            "markdown": {
              "type": "string",
              "description": "Complete Markdown content."
            },
            "autoScroll": {
              "type": "boolean",
              "description": "Automatic scrolling enabled."
            },
            "scrollSpeed": {
              "type": "number",
              "description": "Scrolling speed in pixels per second."
            },
            "scrollPause": {
              "type": "number",
              "description": "Bottom pause in milliseconds."
            }
          },
          "required": [
            "id",
            "title",
            "markdown",
            "autoScroll",
            "scrollSpeed",
            "scrollPause"
          ],
          "additionalProperties": false
        }
      },
      "activeTab": {
        "type": "string",
        "description": "Selected tab ID."
      }
    },
    "required": [
      "tabs",
      "activeTab"
    ],
    "additionalProperties": false
  }
};

const blocksSchema = {type:'array',description:'Ordered named Markdown blocks, when blockId updates are used.',items:{type:'object',properties:{id:{type:'string',description:'Block ID; empty identifies content preceding the first named block.'},markdown:{type:'string',description:'Complete Markdown for this block.'}},required:['id','markdown'],additionalProperties:false}};
for(const schema of [commandResults.state.properties.tabs.items,commandResults.tabs.properties.tabs.items])Object.assign(schema.properties,{blocks:blocksSchema,controls:contentOptions.properties.controls,interaction:contentOptions.properties.interaction,status:contentOptions.properties.status,error:contentOptions.properties.error});

export async function activate(overlay) {
  const call = (name, args = {}) => overlay.host.call(name, args);
  let page = 0, view = 0, node = 0, toolbarPage = 0, toolbarView = 0, toolbarNode = 0;
  let width = 720, height = 480, visible = false, activeTab = 'main', nextTab = 1, resumeToken = 0, lastError = '';
  const tabs = new Map([['main', {id: 'main', title: 'Main', markdown: '', autoScroll: true, scrollSpeed: 18, scrollPause: 1200}]]);
  let work = Promise.resolve();
  const profile = await call('overlay.profile.list');
  const sessionPath = join(dirname(profile.databasePath), 'plugins', 'data', PLUGIN_ID, 'session.json');
  let savedSession = '', restoreOpen = false, saveTimer;
  const scheduleSave=()=>{clearTimeout(saveTimer);saveTimer=setTimeout(saveSession,250);};
  if (existsSync(sessionPath)) {
    const session = JSON.parse(readFileSync(sessionPath, 'utf8'));
    if (session.version !== 1 || !Number.isFinite(session.width) || session.width < 1 || session.width > 8192 ||
        !Number.isFinite(session.height) || session.height < 1 || session.height > 8192 ||
        !Number.isInteger(session.nextTab) || session.nextTab < 1 ||
        !Array.isArray(session.tabs) || !session.tabs.length ||
        !session.tabs.every(tab => typeof tab.id === 'string' && typeof tab.markdown === 'string' &&
          (tab.blocks === undefined || (Array.isArray(tab.blocks) && tab.blocks.every(block => typeof block.id === 'string' && typeof block.markdown === 'string') && new Set(tab.blocks.map(block => block.id)).size === tab.blocks.length))))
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
    const result = work.then(async () => { const value = await task(); scheduleSave(); lastError = ''; return value; });
    work = result.catch(error => { lastError = String(error?.message || error); });
    return result;
  };
  const current = () => tabs.get(activeTab) || tabs.values().next().value;
  const publicTabs = () => [...tabs.values()].map(({id, title, markdown, blocks, autoScroll, scrollSpeed, scrollPause,controls=[],interaction=null,status='',error=''}) =>
    ({id, title, markdown, ...(blocks ? {blocks} : {}), autoScroll, scrollSpeed, scrollPause,controls,interaction,status,error}));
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
    let id;
    if (requested === undefined || requested === null || requested === '') {
      do { id = `tab-${nextTab++}`; } while (tabs.has(id));
    } else id = String(requested);
    if (!tabs.has(id)) tabs.set(id, {id, title: String(input.title || id), markdown: '', autoScroll: true, scrollSpeed: 18, scrollPause: 1200});
    if (input.title !== undefined) tabs.get(id).title = String(input.title || id);
    return tabs.get(id);
  };
  const normalise = value => {
    const input = typeof value === 'string' ? {markdown: value} : (value || {});
    if (input.tabId !== undefined || input.tab !== undefined) activeTab = ensureTab(input).id;
    const tab = current();
    if (input.title !== undefined) tab.title = String(input.title || tab.id);
    if (input.markdown !== undefined) {
      const markdown = String(input.markdown ?? '');
      if (input.blockId !== undefined) {
        // A stable block ID makes repeated deliveries idempotent. Existing
        // unstructured content remains ahead of the first appended block.
        tab.blocks ??= tab.markdown ? [{id:'', markdown:tab.markdown}] : [];
        const block = tab.blocks.find(block => block.id === input.blockId);
        if (block) block.markdown = markdown;
        else tab.blocks.push({id:input.blockId, markdown});
        tab.markdown = tab.blocks.map(block => block.markdown).filter(Boolean).join('\n\n---\n\n');
      } else {
        tab.markdown = markdown;
        delete tab.blocks;
      }
    }
    for(const key of ['interaction','controls','status','error'])if(input[key]!==undefined)tab[key]=input[key];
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
      tabs: publicTabs().filter(item=>item.id===activeTab), activeTab, markdown: tab.markdown, autoScroll: tab.autoScroll,
      scrollSpeed: tab.scrollSpeed, scrollPause: tab.scrollPause, resumeToken,
    }});
  };
  const sendToolbar = () => call('overlay.page.event', {page: toolbarPage, method: 'markdown-container.toolbar.update', payload: {
    page, tabs: publicTabs().map(({id,title})=>({id,title})), activeTab, autoScroll: current().autoScroll, visible,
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
    const created = await call('overlay.page.create', {url: PAGE_URL, width, height});
    page = created.page; view = created.view; node = created.node;
    try {
      const x = Math.max(0, Math.round((output.width - width) / 2));
      const y = Math.max(0, Math.round((output.height - height) / 2));
      await call('overlay.page.attach', {page, output: output.id, x, y, width, height, interactive: true});
      const restored = await call('overlay.view.state.bind', {view, key: 'container'});
      visible = restored.visible;
      // Build the owner-relative toolbar using the restored content dimensions.
      width = Math.round(Math.hypot(...restored.transform.slice(0, 3)));
      height = Math.round(Math.hypot(...restored.transform.slice(4, 7)));
      await waitReady(page);
      const toolbar = await call('overlay.page.create', {url: TOOLBAR_URL, width, height: TOOLBAR_HEIGHT});
      toolbarPage = toolbar.page; toolbarView = toolbar.view;
      await call('overlay.page.attach', {page: toolbarPage, output: output.id, x, y, width, height: TOOLBAR_HEIGHT,
        interactive: true});
      // Generic owner-edge layout follows width/rotation but never stretches
      // toolbar height; the host also keeps its browser viewport in sync.
      toolbarNode = (await call('overlay.scene.node.create', {parent: node, name: 'markdown-toolbar'})).id;
      await call('overlay.scene.view.bind', {view: toolbarView, node: toolbarNode, surface: toolbar.surface});
      await call('overlay.scene.view.overlay', {view: toolbarView, parent: view, layout: {edge: 'top', height: TOOLBAR_HEIGHT}});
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
  }, {userAction:false, toolVisible:false, outputSchema:commandResults.ready,inputSchema: {type: 'object', properties: {
    toolbar: {type: 'boolean', description: 'True for the toolbar document; otherwise initialize the content document.'},
  }, additionalProperties: false}});

  overlay.commands.register('markdown-container.show', 'Show the Markdown container', input => {
    normalise(input); visible = true;
    void serial(async () => { await updatePage({}); visible = true; await call('overlay.view.update', {view, visible: true}); await sendToolbar(); });
    return state();
  }, {outputSchema:commandResults.state,inputSchema: contentInput});
  overlay.commands.register('markdown-container.update', 'Update Markdown container content and settings', input => {
    const wasCreated = Boolean(page); normalise(input); if (!wasCreated) visible = true; void serial(() => updatePage({})); return state();
  }, {outputSchema:commandResults.state,inputSchema: contentInput});
  overlay.commands.register('markdown-container.tab.create', 'Create an independent Markdown tab', input => {
    const previous = activeTab, tab = ensureTab(input || {});
    activeTab = tab.id; normalise(input);
    if (input?.activate === false) activeTab = previous;
    if (!page) visible = true; void serial(() => updatePage({})); return state();
  }, {outputSchema:commandResults.state,inputSchema: contentInput});
  overlay.commands.register('markdown-container.tab.update', 'Update one Markdown tab', input => {
    const previous = activeTab;
    const tab = ensureTab(input || {}); activeTab = tab.id; normalise(input);
    if (input?.activate !== true) activeTab = previous;
    if (!page) visible = true; void serial(() => updatePage({})); return state();
  }, {outputSchema:commandResults.state,inputSchema: contentInput});
  overlay.commands.register('markdown-container.tab.select', 'Select a Markdown tab', input => {
    if (!selectTab(input?.tabId ?? input?.tab ?? input)) return state();
    void serial(async () => { await ensure(); await home(); await send(); await sendToolbar(); }); return state();
  }, {outputSchema:commandResults.state,inputSchema: tabInput});
  overlay.commands.register('markdown-container.tab.close', 'Close a Markdown tab', input => {
    const id = String((input?.tabId ?? input?.tab ?? input) || '');
    const ids = [...tabs.keys()], index = ids.indexOf(id);
    if (tabs.delete(id)) {
      // Tabs own only content/descriptors. Action records and Agent sessions are
      // caller-owned and may also be referenced by another rendering surface.
      if (!tabs.size) activeTab = ensureTab({title: '新标签页'}).id;
      else if (activeTab === id) activeTab = ids[index + 1] || ids[index - 1];
      void serial(async () => { if (page) await send(); if (toolbarPage) await sendToolbar(); });
    }
    return state();
  }, {outputSchema:commandResults.state,inputSchema: tabInput});
  overlay.commands.register('markdown-container.tab.list', 'List Markdown tabs', () => ({tabs: publicTabs(), activeTab}), {outputSchema:commandResults.tabs,inputSchema: noArguments});
  overlay.commands.register('markdown-container.hide', 'Hide the Markdown container', () => {
    visible = false; void serial(async () => { if (view) await call('overlay.view.update', {view, visible: false}); if (toolbarPage) await sendToolbar(); }); return state();
  }, {outputSchema:commandResults.state,inputSchema: noArguments});
  overlay.commands.register('markdown-container.autoscroll', 'Enable or disable Markdown auto-scroll', input => { normalise(typeof input === 'boolean' ? {autoScroll: input} : input); if (page) void serial(async () => { await send(); await sendToolbar(); }); return state(); },
    {outputSchema:commandResults.state,inputSchema: {anyOf: [...contentInput.anyOf, {type: 'boolean', description: 'Enable or disable automatic scrolling for the current tab.'}]}});
  overlay.commands.register('markdown-container.resume', 'Resume Markdown auto-scroll', input => { normalise(input); current().autoScroll = true; ++resumeToken; if (page) void serial(async () => { await send(); await sendToolbar(); }); return state(); }, {outputSchema:commandResults.state,inputSchema: contentInput});
  const navigation = (name, options = {}) => { if (!page) return false; void serial(async () => { await call(name, {page, ...options}); await sendToolbar(); }); return true; };
  overlay.commands.register('markdown-container.back', 'Go back in the Markdown Page', () => { navigation('overlay.page.back'); return state(); }, {outputSchema:commandResults.state,inputSchema: noArguments});
  overlay.commands.register('markdown-container.forward', 'Go forward in the Markdown Page', () => { navigation('overlay.page.forward'); return state(); }, {outputSchema:commandResults.state,inputSchema: noArguments});
  overlay.commands.register('markdown-container.reload', 'Reload the Markdown Page', () => { navigation('overlay.page.reload'); return state(); }, {outputSchema:commandResults.state,inputSchema: noArguments});
  overlay.commands.register('markdown-container.home', 'Return to Markdown content', () => { if (page) void serial(async () => { await home(); await send(); }); return state(); }, {outputSchema:commandResults.state,inputSchema: noArguments});
  overlay.commands.register('markdown-container.destroy', 'Destroy the Markdown container Pages', () => {
    visible = false; void serial(async () => { if (toolbarPage) await call('overlay.page.destroy', {page: toolbarPage}).catch(() => {}); if (page) await call('overlay.page.destroy', {page}).catch(() => {}); page = view = node = toolbarPage = toolbarView = toolbarNode = 0; }); return state();
  }, {outputSchema:commandResults.state,inputSchema: noArguments});
  overlay.commands.register('markdown-container.status', 'Inspect Markdown container state', () => state(), {outputSchema:commandResults.state,inputSchema: noArguments});
  if (restoreOpen) void serial(() => updatePage({}));
  return async()=>{clearTimeout(saveTimer);await work;clearTimeout(saveTimer);saveSession();};
}
