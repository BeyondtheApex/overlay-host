import assert from 'node:assert/strict';
import {mkdtemp,rm} from 'node:fs/promises';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {activate} from '../plugins/clipboard_actions/plugin.mjs';
import {deliverySchema} from '../plugins/acp/workflow.mjs';
const root=await mkdtemp(join(tmpdir(),'clipboard-actions-'));
const commands=new Map(),contracts=new Map(),calls=[];let failPrompt=false,failSource=false;
const overlay={commands:{register(n,d,handler,options){commands.set(n,handler);contracts.set(n,options);return n;},whenRegistered:async()=>{}},host:{async call(n,a){calls.push({n,a});
 if(n==='overlay.profile.list')return {databasePath:join(root,'profile.db')};
 if(n==='overlay.commands.describe')return {inputSchema:{properties:{delivery:deliverySchema}}};
 if(n==='overlay.clipboard.export'){if(failSource)throw Error('clipboard empty');return {attachments:[{kind:'image',name:'img',bufferId:8,consumeBuffer:true}],metadata:{id:String(a.id??123),hasImage:true}};}
 if(n==='acp.session.current.get')return {sessionId:'current'};
 if(n==='acp.prompt'){if(failPrompt)throw Error('busy');return {sessionId:a.sessionId??'new',turnId:'turn',status:'accepted'};}
 return {};
}}};
try{
 await activate(overlay);
 assert.deepEqual(contracts.get('clipboard-actions.config.set').inputSchema.properties.delivery,deliverySchema);
 const shortcut=calls.find(c=>c.n==='overlay.hotkey.default.register').a;assert.equal(shortcut.steps[0].command,'clipboard-actions.ask.latest');assert.equal(shortcut.modifiers,6);
 const result=await commands.get('clipboard-actions.ask.latest')({});assert.equal(result.source.id,'123');const prompt=calls.findLast(c=>c.n==='acp.prompt').a;
 assert.equal(prompt.newSession,true);assert.equal(prompt.makeCurrent,false);assert.equal(prompt.attachments[0].bufferId,8);assert.equal(prompt.tools.length,0);assert(prompt.text.includes('不检索本机'));
 assert(!calls.some(c=>c.n==='acp.page.show'||c.n==='overlay.clipboard.restore'));
 await commands.get('clipboard-actions.config.set')({sessionMode:'fixed',sessionId:'fixed',tools:['test.allowed']});await commands.get('clipboard-actions.ask.item')({id:98,text:'caller prompt'});
 const fixed=calls.findLast(c=>c.n==='acp.prompt').a;assert.equal(fixed.sessionId,'fixed');assert.equal(fixed.text,'caller prompt');assert.equal(fixed.delivery.context.source.id,'98');assert.deepEqual(calls.findLast(c=>c.n==='acp.session.configure').a,{sessionId:'fixed',tools:['test.allowed']});
 failPrompt=true;await assert.rejects(commands.get('clipboard-actions.ask.latest')({}),/busy/);assert(calls.some(c=>c.n==='overlay.buffer.release'&&c.a.id===8));
 failSource=true;await assert.rejects(commands.get('clipboard-actions.ask.latest')({}),/empty/);const error=calls.findLast(c=>c.n==='overlay.command.sequence.run').a.inputs;assert.equal(error.status,'error');assert.equal(error.error,'clipboard empty');assert.equal(error.controls.length,0);
 console.log('PASS clipboard caller-owned defaults, typed ACP contract reuse, fixed session, latest/item sources, scoped tools, buffer cleanup and visible errors');
}finally{await rm(root,{recursive:true,force:true});}
