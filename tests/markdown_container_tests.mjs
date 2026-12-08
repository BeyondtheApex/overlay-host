import assert from 'node:assert/strict';
import {activate} from '../plugins/markdown_container/plugin.mjs';
import {defaultDelivery} from '../plugins/clipboard_actions/defaults.mjs';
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

const overlay={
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
};
const stop=await activate(overlay);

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
assert(calls.filter(item => item.name === 'overlay.page.create').every(item => !item.args.topmost), 'Content and toolbar use normal View layering');
assert(calls.filter(item => item.name === 'overlay.page.attach').every(item => item.args.order === undefined), 'Container must not force itself above IME and other Views');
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

// The actual question preset must preserve reader-owned scroll preferences.
const question={context:{tabId:'question-scroll',title:'Screen question'},turnId:'first-turn',text:'',status:'running',error:'',interaction:null,controls:[]};
const deliverQuestion=phase=>{
  for(const step of defaultDelivery[phase]){
    const args=Object.fromEntries(Object.entries(step.args??{}).map(([key,value])=>[key,
      value?.$input?value.$input.split('.').reduce((data,part)=>data[part],question):value]));
    commands.get(step.command)(args);
  }
};
deliverQuestion('statusSteps');
assert.equal(invoke('status').autoScroll,true,'New question tabs inherit the enabled container default');
invoke('autoscroll',false);
question.status='completed';question.text='# Answer\n\n'+('Explanation.\n\n'.repeat(100));deliverQuestion('steps');
assert.equal(invoke('status').autoScroll,false,'Answer delivery preserves manual pause');
invoke('resume',{scrollSpeed:37,scrollPause:800});deliverQuestion('statusSteps');deliverQuestion('steps');
assert.equal(invoke('status').autoScroll,true,'Later delivery preserves resumed scrolling');
assert.equal(invoke('status').scrollSpeed,37);assert.equal(invoke('status').scrollPause,800);
const firstAnswer=question.text;
question.turnId='second-turn';question.status='running';question.text='';deliverQuestion('statusSteps');
assert.equal(invoke('status').markdown,firstAnswer,'Starting a continuation preserves the previous answer');
question.text='Second answer';question.status='completed';deliverQuestion('steps');deliverQuestion('steps');
assert.equal(invoke('status').markdown,firstAnswer+'\n\n---\n\nSecond answer','Repeated delivery updates a turn without duplicating it');
assert.equal(invoke('status').tabs.find(t=>t.id===question.context.tabId).blocks.length,2);
invoke('tab.update',{tabId:question.context.tabId,blockId:'first-turn',markdown:'Revised first answer'});
assert.equal(invoke('status').markdown,'Revised first answer\n\n---\n\nSecond answer','Named updates preserve block order');
invoke('tab.update',{tabId:question.context.tabId,markdown:'Replace the document'});
assert.equal(invoke('status').tabs.find(t=>t.id===question.context.tabId).blocks,undefined,'Unkeyed updates retain whole-document replacement semantics');
invoke('tab.update',{tabId:question.context.tabId,blockId:'third-turn',markdown:'Append to legacy content'});
assert.equal(invoke('status').markdown,'Replace the document\n\n---\n\nAppend to legacy content');
invoke('tab.close',{tabId:question.context.tabId});
assert.equal(invoke('status').activeTab,baseline);
invoke('tab.create',{tabId:'persisted-blocks',blockId:'one',markdown:'Saved answer',activate:false});
await delay(30);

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
assert.deepEqual(JSON.parse(readFileSync(join(root,'plugins/data/markdown-container/session.json'),'utf8')).tabs.map(t=>t.id),[baseline,'persisted-blocks'],'deleted tabs are not persisted');
const stopRestored=await activate(overlay);
invoke('tab.update',{tabId:'persisted-blocks',blockId:'one',markdown:'Updated after restart',activate:true});
assert.equal(invoke('status').markdown,'Updated after restart');
assert.deepEqual(invoke('status').tabs.find(t=>t.id==='persisted-blocks').blocks,[{id:'one',markdown:'Updated after restart'}],'Block identities survive restart');
await stopRestored();
rmSync(root, {recursive: true, force: true});
console.log('PASS markdown container lifecycle, command updates, state and host-owned attachment');
