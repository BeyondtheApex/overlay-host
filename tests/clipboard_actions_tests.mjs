import assert from 'node:assert/strict';
import {mkdtemp,readFile,writeFile,rm} from 'node:fs/promises';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {activate} from '../plugins/clipboard_actions/plugin.mjs';
import {questionSteps} from '../plugins/clipboard_actions/presets.mjs';
import {defaultPrompt,defaultDelivery,previousDefaultPrompt,previousDefaultDelivery} from '../plugins/clipboard_actions/defaults.mjs';
const root=await mkdtemp(join(tmpdir(),'clipboard-presets-'));
const commands=new Map(),bindings=new Map(),calls=[];
const overlay={commands:{register(n,d,handler){commands.set(n,handler);return n;}},host:{async call(n,a){calls.push(n);
 if(n==='overlay.profile.list')return {databasePath:join(root,'profile.db')};
 if(n==='overlay.hotkey.default.register'){bindings.set(a.id,a);return {};}
 if(n==='overlay.plugin.settings.register')return {};
 throw Error('Preset plugin must not call target capabilities: '+n);
}}};
try{
 await activate(overlay);
 assert.deepEqual([...commands.keys()],['clipboard-actions.config.get','clipboard-actions.config.set']);
 const {config}=commands.get('clipboard-actions.config.get')();
 assert.match(config.prompt,/mode 为 followup/);assert.match(config.prompt,/恰好提供两个/);
 assert.equal(config.delivery.followupChoices.length,1);assert.equal(config.delivery.followupChoices[0].label,'详细解释');
 assert.equal(bindings.size,3);
 for(const binding of bindings.values())for(const phase of ['steps','statusSteps']){
   const delivery=binding.steps.at(-1).args.delivery[phase].$literal;
   for(const step of delivery)if(step.command==='markdown-container.tab.update'){
     assert(!Object.hasOwn(step.args,'autoScroll'),'Question delivery must preserve container scrolling preferences');
     assert.deepEqual(step.args.blockId,{$input:'turnId'},'Each turn updates its own block without replacing earlier answers');
   }
 }
 const latest=bindings.get('clipboard-actions.ask-latest');
 assert.equal(latest.key,65);assert.equal(latest.modifiers,6);
 assert.deepEqual(latest.steps.map(s=>s.command),['overlay.clipboard.export','acp.session.create','acp.prompt']);
 assert.equal(latest.steps[1].args.kind,'ask','New shortcut questions belong to the separate Ask collection');
 assert(!Object.hasOwn(latest.steps[0].args,'id'),'Omitted id selects the newest retained clipboard item');
 assert.deepEqual(latest.steps[2].args.attachments,{$result:'source.attachments'});
 assert.deepEqual(latest.steps[2].args.sessionId,{$result:'session.sessionId'});
 assert.deepEqual(latest.steps[2].args.delivery.steps,{$literal:config.delivery.steps});
 assert.deepEqual(latest.steps[2].args.delivery.followupChoices,{$literal:config.delivery.followupChoices});
 assert.deepEqual(latest.steps[0].onError,[{command:'overlay.buffer.release',args:{ids:{$result:'source.bufferIds'},ignoreMissing:true}}]);
 const screen=bindings.get('clipboard-actions.ask-screen'),window=bindings.get('clipboard-actions.ask-window');
 assert.equal(screen.key,83);assert.equal(window.key,87);
 assert.equal(screen.steps[0].command,'system.screenshot');assert.equal(screen.steps[0].args.target,'cursor');
 assert.equal(window.steps[0].args.target,'foreground');assert.equal(window.steps[1].args.title,'窗口问答');
 await commands.get('clipboard-actions.config.set')({screenTarget:'desktop',sessionMode:'current',maxImageDimension:4096});
 const current=bindings.get('clipboard-actions.ask-screen').steps;
 assert.deepEqual(current.map(s=>s.command),['system.screenshot','acp.session.current.get','acp.session.configure','acp.prompt']);
 assert.equal(current[0].args.target,'desktop');assert.equal(current[0].args.maxImageDimension,4096);
 assert.deepEqual(current[2].args.sessionId,{$result:'session.sessionId'});
 assert.equal(bindings.get('clipboard-actions.ask-window').steps[0].args.target,'foreground');
 await assert.rejects(commands.get('clipboard-actions.config.set')({sessionMode:'fixed',sessionId:''}),/sessionId/);
 await commands.get('clipboard-actions.config.set')({sessionMode:'fixed',sessionId:'fixed',tools:['test.allowed'],title:'自定义'});
 const updated=commands.get('clipboard-actions.config.get')().config;
 const item=questionSteps(updated,'item',{id:98,text:'caller prompt'});
 assert.equal(item[0].args.id,98);assert.deepEqual(item[1],{command:'acp.session.configure',args:{sessionId:'fixed',tools:{$literal:['test.allowed']}}});
 assert.equal(item[2].args.sessionId,'fixed');assert.equal(item[2].args.text,'caller prompt');assert.equal(item[2].args.delivery.context.title,'自定义');
 assert.deepEqual(JSON.parse(await readFile(join(root,'plugins/data/clipboard-actions/config.json'),'utf8')),updated);
 commands.clear();bindings.clear();await activate(overlay);
 assert.deepEqual(commands.get('clipboard-actions.config.get')().config,updated);
 const path=join(root,'plugins/data/clipboard-actions/config.json');
 await writeFile(path,JSON.stringify({...updated,prompt:previousDefaultPrompt,delivery:previousDefaultDelivery}));
 await activate(overlay);
 assert.equal(commands.get('clipboard-actions.config.get')().config.prompt,defaultPrompt);
 assert.deepEqual(commands.get('clipboard-actions.config.get')().config.delivery,defaultDelivery);
 assert.equal(JSON.parse(await readFile(path,'utf8')).prompt,defaultPrompt,'known defaults are migrated durably');
 // The native host reorders JSON object keys, including nested step arguments.
 // A previously saved template must still migrate after the prompt is updated.
 const hostJson=value=>Array.isArray(value)?value.map(hostJson):value&&typeof value==='object'
   ?Object.fromEntries(Object.keys(value).sort().map(key=>[key,hostJson(value[key])])):value;
 assert.notEqual(JSON.stringify(hostJson(previousDefaultDelivery)),JSON.stringify(previousDefaultDelivery),'fixture reproduces native host key reordering');
 await writeFile(path,JSON.stringify(hostJson({...updated,prompt:defaultPrompt,delivery:previousDefaultDelivery})));
 await activate(overlay);
 assert.deepEqual(commands.get('clipboard-actions.config.get')().config.delivery,defaultDelivery,'host key ordering must not suppress default template migration');
 assert.deepEqual(JSON.parse(await readFile(path,'utf8')).delivery,defaultDelivery,'template migration persists independently of prompt migration');
 for(const binding of bindings.values())assert.deepEqual(binding.steps.at(-1).args.delivery.followupChoices,{$literal:defaultDelivery.followupChoices});
 const custom={...updated,prompt:'My custom prompt',delivery:{...previousDefaultDelivery,context:{custom:true}}};
 await writeFile(path,JSON.stringify(custom));await activate(overlay);
 assert.deepEqual(commands.get('clipboard-actions.config.get')().config,custom,'custom prompt and delivery are never replaced');
 assert.deepEqual(JSON.parse(await readFile(new URL('../plugins/clipboard_actions/plugin.json',import.meta.url),'utf8')).dependencies,undefined);
 console.log('PASS dependency-free preset registration, atomic shortcut chains, quoted delivery, sessions, targets and persistence');
}finally{await rm(root,{recursive:true,force:true});}
