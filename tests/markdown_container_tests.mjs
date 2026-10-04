import assert from 'node:assert/strict';
import {activate} from '../plugins/markdown_container/plugin.mjs';
import {mkdtempSync, rmSync, readFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
const root = mkdtempSync(join(tmpdir(), 'markdown-session-'));

const commands = new Map();
const calls = [];
const events = [];
let nextPage = 40;
const auxiliaryViews = new Set();
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));

const stop=await activate({
  commands: {register: (name, _summary, handler, options) => {
    assert(options?.inputSchema && Object.keys(options.inputSchema).length, `${name} must declare its own input schema`);
    commands.set(name, handler);
  }},
  host: {call: async (name, args) => {
    calls.push({name, args});
    if (name === 'overlay.profile.list') return {databasePath: join(root, 'browser.db')};
    if (name === 'overlay.view.state.bind') return {visible: true, transform: [720,0,0,0,0,480,0,0,0,0,1,0,0,0,100,1]};
    if (name === 'overlay.scene.outputs.list') return [{id: 7, kind: 'desktop.overlay', width: 1920, height: 1080}];
    if (name === 'overlay.page.create') { const page = nextPage++; return {page, view: page + 100, node: page + 200, surface: page + 300}; }
    if (name === 'overlay.scene.node.create') return {id: 999};
    if (name === 'overlay.scene.view.overlay') auxiliaryViews.add(args.view);
    if (name === 'overlay.view.update' && auxiliaryViews.has(args.view)) throw Error('View is owner-managed');
    if (name === 'overlay.page.status') return {browserCreated: true, loading: false};
    if (name === 'overlay.page.event') { events.push(args); return true; }
    return {};
  }},
});

const shown = await commands.get('markdown-container.show')({
  markdown: '# Hello\n\n```mermaid\ngraph TD\nA-->B\n```',
  autoScroll: false,
  scrollSpeed: 42,
});
assert.equal(shown.visible, true);
assert.equal(shown.autoScroll, false);
await delay(20);
assert.equal(events.findLast(event => event.method === 'markdown-container.update').payload.markdown.includes('graph TD'), true);
assert(calls.some(item => item.name === 'overlay.page.attach'));
assert(calls.some(item => item.name === 'overlay.scene.view.overlay' && item.args.layout?.edge === 'top' && item.args.layout.height === 52));
assert.equal(commands.get('markdown-container.status')().error, '');

const updated = await commands.get('markdown-container.update')('![image](https://example.test/image.png)');
await delay(20);
assert.equal(updated.markdown, '![image](https://example.test/image.png)');
assert(!calls.some(item => item.name === 'overlay.plugin.network.allow'), 'browser image elements load their own URLs');
assert.equal(calls.filter(item => item.name === 'overlay.page.create').length, 2);

const invoke = (suffix, input) => commands.get(`markdown-container.${suffix}`)(input);
invoke('tab.create', {tabId:'tab-1',markdown:'reserved id',activate:false});
const generated = invoke('tab.create', {markdown:'generated id'}).activeTab;
assert.notEqual(generated, 'tab-1', 'automatic IDs cannot replace caller tabs');
invoke('tab.create', {tabId:'right',markdown:'right'});
invoke('tab.select', {tabId:generated});
assert.equal(invoke('tab.close', {tabId:generated}).activeTab,'right','close selects right neighbour');
assert.equal(invoke('tab.close', {tabId:'main'}).activeTab,'right','inactive close preserves selection');
assert.equal(invoke('tab.close', {tabId:'right'}).activeTab,'tab-1','last position selects left neighbour');
const empty = invoke('tab.close', {tabId:'tab-1'});
assert.equal(empty.tabs.length,1);
assert.equal(empty.markdown,'');
assert.notEqual(empty.activeTab,'tab-1','last tab is replaced with a fresh empty document');
const baseline = empty.activeTab;
for (let i=0;i<40;i++) {
  invoke('tab.create',{tabId:`temporary-${i}`,markdown:'x'.repeat(10000),controls:[{id:`action-${i}`}],interaction:{id:`dialog-${i}`}});
  invoke('tab.close',{tabId:`temporary-${i}`});
}
await delay(30);
assert.equal(invoke('status').tabs.length,1);
assert.equal(invoke('status').activeTab,baseline);
assert.equal(invoke('status').error,'');
assert.equal(calls.filter(item => item.name === 'overlay.page.create').length,2,'tabs share the existing Pages');
assert.deepEqual(events.findLast(e=>e.method==='markdown-container.update').payload.tabs[0].controls,[]);
assert.equal(events.findLast(e=>e.method==='markdown-container.update').payload.tabs[0].interaction,null);

await commands.get('markdown-container.hide')();
await delay(20);
assert.equal((await commands.get('markdown-container.status')()).visible, false);
assert.equal(commands.get('markdown-container.status')().error, '');
await commands.get('markdown-container.show')({});
await delay(20);
assert.equal(commands.get('markdown-container.status')().error, '');
await commands.get('markdown-container.destroy')();
await delay(20);
assert.equal((await commands.get('markdown-container.status')()).page, 0);
await stop(); // Debounced content persistence flushes on plugin shutdown.
assert.equal(JSON.parse(readFileSync(join(root, 'plugins/data/markdown-container/session.json'), 'utf8')).open, false);
assert.deepEqual(JSON.parse(readFileSync(join(root,'plugins/data/markdown-container/session.json'),'utf8')).tabs.map(t=>t.id),[baseline],'deleted tabs are not persisted');
rmSync(root, {recursive: true, force: true});
console.log('PASS markdown container lifecycle, command updates, state and host-owned attachment');
