// Real native providers, script-plugin runner and host sequence executor.
// The ACP agent is a local protocol fixture; no external model or user profile.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {createInterface} from 'node:readline';
import {mkdtemp,readFile,rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../plugins/mcp_gateway/host-client.mjs';
const root=await mkdtemp(join(tmpdir(),'overlay-question-chains-')),record=join(root,'agent.jsonl');
let native,exited,client,stderr='';
async function call(name,args={}){const r=await client.request(name,args);if(r.code)throw Error(name+': '+r.error);return JSON.parse(r.result||'null');}
async function until(fn){for(let i=0;i<500;i++){const v=await fn();if(v)return v;await delay(20);}throw Error('Timed out waiting for fixture');}
async function operation(id){return until(async()=>{const o=await call('overlay.operation.query',{id});return ['succeeded','failed','canceled'].includes(o.state)?o:null;});}
async function run(id){const start=await call('overlay.hotkey.run',{id});const op=await operation(start.operation);assert.equal(op.state,'succeeded',op.error);return JSON.parse(op.result).results;}
async function complete(answer){return until(async()=>{
 const {sessions}=await call('acp.session.list',{kind:'ask'}),session=sessions.find(s=>s.id===answer.sessionId),turn=session?.turn;
 if(['error','cancelled'].includes(turn?.status))throw Error(turn.error||turn.status);if(turn?.deliveryError)throw Error(turn.deliveryError);
 if(session?.status!=='idle'||turn?.status!=='completed'||turn.deliveryStatus!=='completed')return null;
 return (await call('test.deliveries')).findLast(d=>d.turnId===answer.turnId&&d.status==='completed');
});}
try{
 native=spawn(resolve(process.argv[2]??'build/overlay_system_plugin_tests.exe'),['--serve',root],{windowsHide:true,stdio:['pipe','pipe','pipe']});
 exited=new Promise((r,j)=>{native.once('exit',r);native.once('error',j);});native.stderr.on('data',s=>stderr+=s);
 const lines=createInterface({input:native.stdout});
 const port=await Promise.race([new Promise(r=>lines.once('line',line=>r(Number(line)))),exited.then(code=>{throw Error('Native fixture exited '+code+': '+stderr);})]);
 assert(port>0);client=new HostClient(port,15000);await client.connect();
 const catalog=await call('overlay.commands.list');
 const names=catalog.map(c=>c.name);
 for(const name of ['clipboard-actions.ask.latest','clipboard-actions.ask.item','clipboard-actions.ask.screen','clipboard-actions.status'])assert(!names.includes(name));
 await call('acp.config.set',{command:process.execPath,args:[resolve('tests/fake_acp_agent.mjs')],cwd:root,env:{FAKE_FEATURES:'1',FAKE_RECORD:record}});
 await call('clipboard-actions.config.set',{prompt:'explain-screen-fixture',maxImageDimension:256,delivery:{steps:[{command:'test.target',args:{$input:''}}],statusSteps:[{command:'test.target',args:{$input:''}}]}});
 const bindings=(await call('overlay.hotkey.list')).bindings.filter(b=>b.id.startsWith('clipboard-actions.'));
 assert.equal(bindings.length,3);assert(bindings.every(b=>b.available&&b.steps.length===3));
 for(const [suffix,target,title] of [['screen','cursor','屏幕问答'],['window','foreground','窗口问答']]){
   const {source,answer}=await run('clipboard-actions.ask-'+suffix),final=await complete(answer);
   assert(final,JSON.stringify({answer,delivered:await call('test.deliveries')}));assert.equal(final.text,'你好 explain-screen-fixture');assert.equal(final.context.title,title);assert.equal(final.context.source.target,target);
   assert.deepEqual(source.bufferIds,source.attachments.map(a=>a.bufferId));
   const messages=(await readFile(record,'utf8')).trim().split('\n').map(JSON.parse);
   const image=messages.findLast(m=>m.method==='session/prompt').params.prompt.find(c=>c.type==='image');
   assert.equal(image.mimeType,'image/png');const png=Buffer.from(image.data,'base64');
   assert.deepEqual(png.subarray(0,8),Buffer.from([137,80,78,71,13,10,26,10]));
   assert.equal(png.readUInt32BE(16),source.metadata.width);assert.equal(png.readUInt32BE(20),source.metadata.height);assert.equal(png.length,source.metadata.bytes);
   assert.deepEqual(await call('overlay.buffer.list',{owner:'system'}),[]);
   const next=await call('acp.prompt',{sessionId:answer.sessionId,expectedTurnId:answer.turnId,text:'follow-up'});
   assert.equal((await complete(next)).context.source.target,target);
 }
 const latest=await run('clipboard-actions.ask-latest');await complete(latest.answer);
 assert.equal(latest.source.metadata.id,'2');
 const messages=(await readFile(record,'utf8')).trim().split('\n').map(JSON.parse);
 assert(messages.findLast(m=>m.method==='session/prompt').params.prompt.some(p=>p.type==='text'&&p.text==='newest clipboard fixture'));
 assert.deepEqual(await call('overlay.buffer.list',{owner:'clipboard-export'}),[]);
 assert.equal((await call('acp.session.current.get')).sessionId,null);assert.equal((await call('acp.session.list')).visible,false);
 // Failure after capture must compensate the successful source step.
 await call('clipboard-actions.config.set',{sessionMode:'fixed',sessionId:'missing-session'});
 const failed=await operation((await call('overlay.hotkey.run',{id:'clipboard-actions.ask-screen'})).operation);
 assert.equal(failed.state,'failed');assert.match(failed.error,/session not found/);assert(!JSON.parse(failed.result).cleanupErrors);
 assert.deepEqual(await call('overlay.buffer.list',{owner:'system'}),[]);
 console.log('PASS real hotkey chains: screen/window PNG and newest clipboard -> ACP -> delivery, follow-up, no wrappers, hidden panel and buffer cleanup');
}finally{
 client?.close();
 if(native&&native.exitCode===null){native.stdin.end('\n');const timer=setTimeout(()=>native.kill(),5000);await exited;clearTimeout(timer);}
 await rm(root,{recursive:true,force:true});
}
