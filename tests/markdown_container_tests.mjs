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

await activate({
  commands: {register: (name, _summary, handler) => commands.set(name, handler)},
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
assert.equal(commands.get('markdown-container.status')().error, '');

const updated = await commands.get('markdown-container.update')('![image](https://example.test/image.png)');
await delay(20);
assert.equal(updated.markdown, '![image](https://example.test/image.png)');
assert(!calls.some(item => item.name === 'overlay.plugin.network.allow'), 'browser image elements load their own URLs');
assert.equal(calls.filter(item => item.name === 'overlay.page.create').length, 2);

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
assert.equal(JSON.parse(readFileSync(join(root, 'plugins/data/markdown-container/session.json'), 'utf8')).open, false);
rmSync(root, {recursive: true, force: true});
console.log('PASS markdown container lifecycle, command updates, state and host-owned attachment');
