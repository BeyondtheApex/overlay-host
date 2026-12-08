import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {mkdtemp,mkdir,writeFile,readFile} from 'node:fs/promises';
import {join,resolve} from 'node:path';
import {tmpdir} from 'node:os';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../plugins/mcp_gateway/host-client.mjs';
import {assertCommandCoverage} from './command_schema_coverage.mjs';
const exe=resolve(process.argv[2] || 'build/overlay_host.exe');
const root=await mkdtemp(join(process.env.OVERLAY_TEST_TMP || tmpdir(),'overlay-boundary-'));
let host,exit,client,stderr='';
const evidence={};
async function until(fn,label,timeout=30000){const end=Date.now()+timeout;let last;while(Date.now()<end){if(host?.exitCode!==null)throw Error('host exited: '+stderr);try{const x=await fn();if(x)return x;}catch(e){last=e;}await delay(40);}throw Error(label+': '+last);}
async function call(name,args={},scope){const r=await client.request(name,args,scope);assert.equal(r.code,0,`${name}: ${r.error}`);return JSON.parse(r.result||'null');}
async function start(){
  host=spawn(exe,['--data-dir='+join(root,'data')],{windowsHide:true,stdio:['ignore','pipe','pipe']});
  exit=new Promise((res,rej)=>{host.once('exit',res);host.once('error',rej);});host.stdout.resume();host.stderr.on('data',x=>stderr+=x);
  await until(async()=>{const c=new HostClient(43127,1000);try{await c.connect();client=c;return true;}catch(e){c.close();throw e;}},'control server');client.timeout=12000;
  await until(async()=> (await call('overlay.script.list')).includes('workspace-manager'),'catalog restore');
  await until(async()=> (await call('overlay.package.list')).filter(x=>x.enabled && !x.shadowed).every(x=>x.active),'all enabled packages');
}
async function stop(){await call('overlay.shutdown');client.close();client=null;assert.equal(await Promise.race([exit,delay(15000).then(()=>{throw Error('shutdown timed out');})]),0);host=null;}
async function fixture(id,source,extra={}){const path=join(root,id);await mkdir(path,{recursive:true});await writeFile(join(path,'plugin.json'),JSON.stringify({id,version:'1',kind:'script',entry:'plugin.mjs',...extra}));await writeFile(join(path,'plugin.mjs'),source);return path;}
try{
  await start();
  evidence.catalog=await call('overlay.package.list');assert(evidence.catalog.length>=8);assert(evidence.catalog.find(x=>x.id==='acp').bundled);
  const sample=await call('overlay.script.load',{id:'script-sample-test',root:resolve('plugins/script_sample')});
  assert.equal(sample.id,'script-sample-test');await call('script.sample.status');await call('overlay.script.stop',{id:sample.id});
  for(const [id,body] of [
    ['bad-root',`overlay.commands.register('bad.schema','bad',()=>true,{inputSchema:'invalid-schema-root'});`],
    ['bad-type',`overlay.commands.register('bad.schema','bad',()=>true,{inputSchema:{type:'nonsense'}});`],
    ['duplicate',`overlay.commands.register('overlay.status','duplicate',()=>true,{inputSchema:{type:'object'}});`],
    ['bad-array',`process.stdout.write('[]\\n');`],
    ['bad-field',`process.stdout.write(JSON.stringify({type:'registerCommand',name:42})+'\\n');`]
  ]){
    const path=await fixture(id,`export async function activate(overlay){ overlay.commands.register('fixture.rollback','rollback',()=>true,{inputSchema:{type:'object',additionalProperties:false}});${body} }`);
    const result=await client.request('overlay.script.load',{id,root:path});assert.notEqual(result.code,0,id);assert(result.error);
    assert(!(await call('overlay.script.list')).includes(id));assert.equal((await client.request('fixture.rollback')).code,2);
    await call('overlay.status');evidence[id]=result;
  }
  const forward=await fixture('forwarder',`let later=null;
    export async function activate(overlay){
      await overlay.host.call('overlay.package.list');
      const options={inputSchema:{type:'object',additionalProperties:false}};
      overlay.commands.register('fixture.forward','forward',()=>overlay.host.call('overlay.status'),options);
      overlay.commands.register('fixture.later','later',()=>{setTimeout(async()=>{try{later=await overlay.host.call('overlay.status');}catch(e){later={error:e.message};}},30);return true;},options);
      overlay.commands.register('fixture.result','result',()=>later,options);
      overlay.commands.register('fixture.nested','nested',()=>overlay.host.call('fixture.forward'),options);
      overlay.commands.register('fixture.echo','scalar transport',input=>input,{inputSchema:{type:['boolean','null']},outputSchema:{type:['boolean','null']}});
      overlay.commands.register('fixture.bad-output','bad output',()=>({ok:'wrong'}),{...options,outputSchema:{type:'object',required:['ok'],properties:{ok:{type:'boolean'}},additionalProperties:false}});
    }`);
  await call('overlay.package.link',{id:'forwarder',version:'1',kind:'script',source:forward,enable:true});
  assert.notEqual((await client.request('fixture.forward',{},['fixture.forward'])).code,0);
  await call('fixture.forward',{},['fixture.forward','overlay.status']);
  await call('fixture.nested');
  await call('fixture.nested',{},['fixture.nested','fixture.forward','overlay.status']);
  assert.notEqual((await client.request('fixture.nested',{},['fixture.nested','fixture.forward'])).code,0);
  assert.equal(await call('fixture.echo',null),null);
  const scalarTask=await call('overlay.task.schedule',{command:'fixture.echo',arguments:true});
  const scalarResult=await until(async()=>{const op=await call('overlay.operation.query',{id:scalarTask.operation});return op.state==='succeeded' && op;},'scheduled scalar command');
  assert.equal(JSON.parse(scalarResult.result),true);
  assert.match((await client.request('fixture.bad-output')).error,/output schema mismatch/);
  await call('fixture.later',{},['fixture.later']);
  assert.match((await until(()=>call('fixture.result'),'late result')).error,/scope/);
  for(const name of ['overlay.command.sequence.run','overlay.task.schedule']){
    const args=name.includes('sequence')?{steps:[{command:'overlay.status'}]}:{command:'overlay.status',delayMs:10};
    const op=await call(name,args,[name]);
    const status=await until(async()=>{const s=await call('overlay.operation.query',{id:op.operation});return ['failed','succeeded'].includes(s.state)&&s;},name);
    assert.equal(status.state,'failed');assert.match(status.error,/scope/);evidence[name]=status;
  }
  await call('overlay.package.remove',{id:'forwarder'});
  // A plugin that corrupts the protocol after ready must lose its handlers,
  // remain diagnosable, and restart cleanly through the ordinary catalog.
  const runtimePath=await fixture('runtime-failure',`import {spawn} from 'node:child_process';export async function activate(overlay){
    const child=spawn(process.execPath,['-e','setInterval(()=>{},1000)'],{stdio:'ignore',windowsHide:true});
    overlay.commands.register('fixture.break','break transport',input=>{setTimeout(()=>{if(input.schema)overlay.commands.register('fixture.invalid','invalid',()=>true,{inputSchema:{type:'nonsense'}});else process.stdout.write('[]\\n');},30);return {pid:child.pid};},{inputSchema:{type:'object',properties:{schema:{type:'boolean'}},additionalProperties:false}});
  }`);
  await call('overlay.package.link',{id:'runtime-failure',version:'1',kind:'script',source:runtimePath,enable:true});
  const descendant=await call('fixture.break');
  await until(async()=>!(await call('overlay.package.list')).find(x=>x.id==='runtime-failure').active,'quarantine failed plugin');
  await until(async()=>(await client.request('fixture.break')).code===2,'remove failed registrations');
  await until(()=>{try{process.kill(descendant.pid,0);return false;}catch(error){return error.code==='ESRCH';}},'terminate failed plugin descendants');
  const failed=(await call('overlay.runtime.inventory')).runtimes.find(x=>x.id==='runtime-failure');
  assert.equal(failed.state,'failed');assert.match(failed.error,/protocol/);evidence.runtimeFailure=failed;
  await call('overlay.status');
  await call('overlay.package.start',{id:'runtime-failure'});
  assert((await call('overlay.commands.list')).some(x=>x.name==='fixture.break'));
  await call('fixture.break',{schema:true});
  await until(async()=>!(await call('overlay.package.list')).find(x=>x.id==='runtime-failure').active,'failed dynamic registration');
  assert.equal((await client.request('fixture.invalid')).code,2);
  await call('overlay.package.start',{id:'runtime-failure'});
  await call('overlay.package.remove',{id:'runtime-failure'});

  const missing=await fixture('required-missing','export function activate(){}',{dependencies:['absent-dependency']});
  assert.match((await client.request('overlay.package.link',{id:'required-missing',version:'1',kind:'script',source:missing,enable:true})).error,/required plugin/);
  await call('overlay.package.remove',{id:'required-missing'});
  const optional=await fixture('optional-missing','export function activate(){}',{optionalDependencies:['absent-dependency']});
  await call('overlay.package.link',{id:'optional-missing',version:'1',kind:'script',source:optional,enable:true});
  await call('overlay.package.remove',{id:'optional-missing'});
  const base=await fixture('dependency-base','export function activate(){}');
  const dependent=await fixture('dependent','export function activate(){}',{dependencies:['dependency-base']});
  await call('overlay.package.link',{id:'dependency-base',version:'1',kind:'script',source:base,enable:true});
  await call('overlay.package.link',{id:'dependent',version:'1',kind:'script',source:dependent,enable:true});
  for(const operation of ['stop','disable','remove'])assert.match((await client.request('overlay.package.'+operation,{id:'dependency-base'})).error,/required by running/);
  await call('overlay.package.stop',{id:'dependent'});await call('overlay.package.stop',{id:'dependency-base'});
  await call('overlay.package.start',{id:'dependent'});
  assert((await call('overlay.package.list')).find(x=>x.id==='dependency-base').active,'starting dependent restores required dependency first');
  await call('overlay.package.link',{id:'dependency-base',version:'2',kind:'script',source:base,enable:true});
  await call('overlay.package.stop',{id:'dependent'});await call('overlay.package.stop',{id:'dependency-base'});
  await call('overlay.package.start',{id:'dependency-base'});
  assert((await call('overlay.package.list')).find(x=>x.id==='dependency-base' && x.version==='2').active,'runtime start must choose the enabled version');
  await call('overlay.script.stop',{id:'dependency-base'});
  await writeFile(join(base,'plugin.json'),JSON.stringify({entry:'plugin.mjs',dependencies:['dependent']}));
  assert.match((await client.request('overlay.package.start',{id:'dependency-base'})).error,/dependency cycle/);
  await writeFile(join(base,'plugin.json'),JSON.stringify({entry:'plugin.mjs'}));
  await call('overlay.package.remove',{id:'dependent'});
  await call('overlay.package.remove',{id:'dependency-base',version:'2'});
  await call('overlay.package.remove',{id:'dependency-base',version:'1'});
  const brokenOptional=await fixture('broken-optional','export function activate(){}');
  await call('overlay.package.link',{id:'broken-optional',version:'1',kind:'script',source:brokenOptional,enable:true});
  await call('overlay.package.stop',{id:'broken-optional'});
  await writeFile(join(brokenOptional,'plugin.mjs'),'export function activate(){throw Error("optional failed")}');
  const independent=await fixture('independent','export function activate(){}',{optionalDependencies:['broken-optional']});
  await call('overlay.package.link',{id:'independent',version:'1',kind:'script',source:independent,enable:true});
  assert((await call('overlay.package.list')).find(x=>x.id==='independent').active);
  await call('overlay.package.remove',{id:'independent'});await call('overlay.package.remove',{id:'broken-optional'});
  // Runtime behavior must follow arbitrary plugin declarations, not a known ID.
  const policy=await fixture('declared-shell',`export async function activate(overlay){
    await overlay.host.call('overlay.page.create',{url:'about:blank#declared-shell',width:64,height:64});
  }`,{runtime:{role:'shell',userTransform:false,userStop:false}});
  await call('overlay.package.link',{id:'declared-shell',version:'1',kind:'script',source:policy,enable:true});
  const policyInventory=await until(async()=>{const inventory=await call('overlay.runtime.inventory');return inventory.pages.some(x=>x.owner==='declared-shell') && inventory.views.some(x=>x.owner==='declared-shell') && inventory;},'declared shell resources');
  assert(policyInventory.pages.filter(x=>x.owner==='declared-shell').every(x=>x.category==='host'));
  assert(policyInventory.views.filter(x=>x.owner==='declared-shell').every(x=>!x.canTransform));
  assert.equal(policyInventory.runtimes.find(x=>x.id==='declared-shell').stopCommand,'');
  await call('overlay.package.remove',{id:'declared-shell'});
  for(const [name,args] of [
    ['overlay.page.navigate',{page:1}],['overlay.command.sequence.run',{steps:[{}]}],
    ['overlay.hotkey.apply',{changes:[{}]}],['overlay.runtime.view.transform',{view:1,matrix:[1,2]}],
    ['acp.prompt',{}],['acp.permission.respond',{requestId:'absent'}]
  ]){const r=await client.request(name,args);assert.equal(r.code,1,name);assert(!/^(page URL|matrix must|text is required|permission request not found)/.test(r.error),name+' reached its handler');}
  evidence.schemas=await call('overlay.commands.list');
  evidence.coverage=assertCommandCoverage(evidence.schemas);
  assert.equal(evidence.schemas.filter(x=>!x.inputMethod && x.owner!=='host' && !x.outputSchema).length,0,'every bundled non-IME plugin owns an output contract');
  for(const name of ['acp.page.ready','view-editor.ready','markdown-container.ready','webpage-toolbar.ready'])assert.equal(evidence.schemas.find(x=>x.name===name).toolVisible,false,name);
  await call('overlay.package.disable',{id:'acp'});assert(!(await call('overlay.script.list')).includes('acp'));
  await call('overlay.package.remove',{id:'markdown-container'});
  await stop();await start();assert(!(await call('overlay.script.list')).includes('acp'));
  assert.equal((await call('overlay.package.list')).find(x=>x.id==='acp').enabled,false);
  assert(!(await call('overlay.package.list')).some(x=>x.id==='markdown-container'),'removed bundle must not reappear after restart');
  await call('overlay.package.enable',{id:'acp'});await call('acp.session.list');
  await call('overlay.package.stop',{id:'acp'});await call('overlay.package.start',{id:'acp'});await call('acp.session.list');
  await stop();
  console.log('Plugin load/reentry, registration rollback, malformed IPC, scoped async dispatch, schemas and persistent bundled lifecycle passed.');
}finally{client?.close();if(host?.exitCode===null){host.kill();await exit;}await writeFile(join(root,'evidence.json'),JSON.stringify(evidence,null,2));await writeFile(join(root,'host.stderr.log'),stderr);console.log('Evidence: '+root);}
