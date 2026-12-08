import assert from 'node:assert/strict';
import {mkdtemp,rm,writeFile,readdir,mkdir,stat} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {setTimeout as delay} from 'node:timers/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {performance} from 'node:perf_hooks';
import {SessionStore} from '../plugins/acp/store.mjs';
import {SessionLibrary,defaultPolicy,validatePolicy} from '../plugins/acp/session-library.mjs';
import {activate} from '../plugins/acp/plugin.mjs';

const root=await mkdtemp(join(tmpdir(),'acp-library-')),stores=[];
const day=86400000,now=Date.now();
const session=(id,extra={})=>({id,kind:'ask',title:id,cwd:root,createdAt:now,updatedAt:now,archivedAt:null,status:'idle',messageCount:0,...extra});
async function fixture(name,policy={}){
  const store=new SessionStore(join(root,name));stores.push(store);await store.load({lazy:true});
  const sessions=new Map(),permissions=new Set(),released=[];let current=null,library;
  const hooks={current:()=>current,clearCurrent:id=>{if(id===current)current=null;},hasPermission:id=>permissions.has(id),
    release:s=>released.push(s.id),revoke:async()=>{},persist:async()=>{await store.save(sessions,current);library.trim();},
    remove:async s=>{await store.remove(s.id);sessions.delete(s.id);}};
  library=new SessionLibrary(store,sessions,hooks,policy);
  return {store,sessions,permissions,released,hooks,library,select:id=>{current=id;}};
}
let stop;
try{
  const f=await fixture('large',{enabled:false});
  const start=performance.now();f.store.db.exec('BEGIN');
  for(let i=0;i<10000;i++)f.store.update(session('ask-'+String(i).padStart(5,'0'),{updatedAt:now-Math.floor(i/3)}));
  for(let i=0;i<120;i++)f.store.update(session('chat-'+i,{kind:'chat'}));
  for(let i=0;i<80;i++)f.store.update(session('archived-'+i,{archivedAt:now-day}));
  f.store.db.exec('COMMIT');
  const seededMs=performance.now()-start;
  await writeFile(f.store.path('ask-00000'),'invalid cold history\n');
  const listed=new Set(),timings=[];let cursor;
  const revision=f.store.revision;
  do{
    const before=performance.now(),page=f.library.list({kind:'ask',cursor});timings.push(performance.now()-before);
    assert(page.sessions.length<=50);assert.equal(page.counts.ask,10000);
    for(const item of page.sessions){assert(!listed.has(item.id),'keyset pages do not repeat equal timestamps');listed.add(item.id);}
    cursor=page.nextCursor;
  }while(cursor);
  assert.equal(listed.size,10000);assert.equal(f.sessions.size,0);assert.equal(f.store.loaded.size,0);
  assert.equal(f.store.revision,revision,'listing does not rewrite metadata');
  assert.equal(f.store.list().sessions.length,50);assert.equal(f.store.list({kind:'ask',archived:true}).counts.archived,80);
  assert.throws(()=>f.store.list({limit:101}),/filter/);
  assert.throws(()=>f.store.list({cursor:f.store.list({kind:'ask'}).nextCursor}),/cursor/);
  assert.throws(()=>f.library.get('ask-00000').messages,/JSON|Unexpected/,'a bad cold history affects only explicit access');
  f.select('chat-0');f.library.get('chat-0');
  for(let i=1;i<250;i++)f.library.get('ask-'+String(i).padStart(5,'0')).messages;
  assert(f.sessions.size<=16);assert(f.store.loaded.size<=16);assert(f.store.saved.size<=16);assert(f.sessions.has('chat-0'));
  const dirty=f.library.get('ask-00500');dirty.messages.push({id:'m',role:'user',content:'durable text',at:now});f.store.touch(dirty.id);
  for(let i=501;i<550;i++)f.library.get('ask-'+String(i).padStart(5,'0')).messages;
  assert(f.sessions.has(dirty.id),'unsaved history cannot be evicted');
  await f.hooks.persist();f.library.trim(now+120000,0);assert(!f.sessions.has(dirty.id));
  assert.equal(f.library.get(dirty.id).messages[0].content,'durable text');
  timings.sort((a,b)=>a-b);
  console.log(JSON.stringify({sessions:10200,seededMs:Math.round(seededMs),pageP95Ms:Number(timings[Math.floor(timings.length*.95)].toFixed(2)),cached:f.sessions.size,loadedHistories:f.store.loaded.size}));

  const p=await fixture('retention',{archiveAfterDays:7,maxActive:0});
  for(const id of ['old','current','running','busy','connecting','permission','interaction'])p.store.update(session(id,{updatedAt:now-10*day}));
  p.store.update(session('ordinary',{kind:'chat',updatedAt:now-100*day}));
  p.store.update(session('recent'));
  p.select('current');p.library.get('current');
  p.library.get('running').status='running';p.library.get('busy').busy='test';p.library.get('connecting').connection='connecting';
  p.permissions.add('permission');p.library.get('interaction').turn={interactionId:'question'};
  assert.deepEqual(await p.library.cleanup(),{archived:1,deleted:0,skipped:1,hasMore:false});
  assert(p.store.get('old').archivedAt);assert(!p.store.get('ordinary').archivedAt);
  for(const id of ['current','running','busy','connecting','permission','interaction'])assert(!p.store.get(id).archivedAt,id+' remains protected');
  assert.equal((await p.library.cleanup()).archived,0,'maintenance is idempotent');
  await p.library.archive(p.library.get('old'),false);assert(!p.store.get('old').archivedAt);assert(p.store.get('old').updatedAt>=now);
  await assert.rejects(p.library.archive(p.library.get('running')),/不能归档/);
  await assert.rejects(p.library.archive(p.library.get('ordinary')),/仅 Ask/);

  const c=await fixture('counts',{archiveAfterDays:0,maxActive:3});
  c.store.db.exec('BEGIN');for(let i=0;i<120;i++)c.store.update(session('n-'+i,{updatedAt:now-i}));c.store.db.exec('COMMIT');
  const first=await c.library.cleanup();assert.equal(first.archived,50);assert(first.hasMore);
  let archived=first.archived,result=first;
  while(result.hasMore){result=await c.library.cleanup();archived+=result.archived;}
  assert.equal(archived,117);assert.equal(c.store.counts().ask,3);assert.equal(c.store.counts().archived,117);
  assert.equal(c.store.get('n-0').archivedAt,null);assert.equal(c.store.get('n-2').archivedAt,null);
  assert.equal((await c.library.cleanup()).deleted,0,'default policy never permanently deletes');
  c.library.policy=validatePolicy({archiveAfterDays:0,maxActive:0,maxArchived:4});
  let deleted=0;do{result=await c.library.cleanup();deleted+=result.deleted;}while(result.hasMore);
  assert.equal(deleted,113);assert.equal(c.store.counts().archived,4);

  const d=await fixture('delete-lock',{archiveAfterDays:0,maxActive:0,deleteAfterDays:1});
  d.store.update(session('expired',{archivedAt:now-2*day}));
  let entered,unlock;const removing=new Promise(r=>{entered=r;}),gate=new Promise(r=>{unlock=r;});
  const remove=d.hooks.remove;d.hooks.remove=async s=>{entered();await gate;await remove(s);};
  const cleaning=d.library.cleanup();await removing;
  assert.equal(d.library.get('expired').busy,'cleanup');assert(d.library.protected(d.library.get('expired')));
  await assert.rejects(d.library.archive(d.library.get('expired'),false),/不能归档/);
  unlock();assert.equal((await cleaning).deleted,1);assert(!d.store.has('expired'));

  const scheduled=await fixture('scheduled',{archiveAfterDays:1,maxActive:0});
  scheduled.store.update(session('auto',{updatedAt:now-2*day}));
  await new Promise((resolve,reject)=>{
    const timeout=setTimeout(()=>reject(Error('Automatic maintenance did not run')),2000);
    scheduled.library.schedule(error=>{clearTimeout(timeout);reject(error);},()=>{clearTimeout(timeout);resolve();},5);
  });
  assert(scheduled.store.get('auto').archivedAt);await scheduled.library.stop();
  scheduled.library.policy=validatePolicy({enabled:false,archiveAfterDays:1,maxActive:0});
  scheduled.store.update(session('manual',{updatedAt:now-2*day}));
  assert.equal((await scheduled.library.cleanup()).archived,1,'manual cleanup remains available when the periodic timer is disabled');

  const legacyDir=join(root,'legacy');await mkdir(legacyDir);
  await writeFile(join(legacyDir,'sessions.json'),JSON.stringify({current:'regular',sessions:[
    session('regular',{kind:undefined,workflow:{},messages:[{role:'user',content:'normal'}]}),
    session('question',{kind:undefined,workflow:{delivery:{}},messages:[{role:'assistant',content:'legacy answer'}]}),
  ]}));
  const legacy=new SessionStore(legacyDir);stores.push(legacy);const migrated=await legacy.load({lazy:true});
  assert.equal(migrated.current,'regular');assert.equal(migrated.sessions.length,0);assert.equal(legacy.get('regular').kind,'chat');assert.equal(legacy.get('question').kind,'ask');
  assert.equal(legacy.get('question').messages[0].content,'legacy answer');await legacy.close();
  await legacy.load({lazy:true});assert.equal(legacy.get('question').messages.length,1,'restart does not duplicate migrated history');
  await assert.rejects(stat(join(legacyDir,'sessions.json')),{code:'ENOENT'});

  assert.deepEqual(validatePolicy({}),defaultPolicy);
  for(const value of [{maxActive:-1},{intervalMinutes:0},{deleteAfterDays:1.5},{enabled:'true'},{unknown:1}])assert.throws(()=>validatePolicy(value),/Invalid Ask policy/);
  const commands=new Map(),dataRoot=join(root,'plugin');await mkdir(dataRoot);
  const call=async(name,args={})=>{
    if(name==='overlay.profile.list')return {databasePath:join(dataRoot,'profile.db')};
    if(name==='overlay.plugin.settings.register'||name==='command-templates.action.revoke')return {};
    if(commands.has(name))return commands.get(name)(args);
    throw Error('Unexpected call: '+name);
  };
  const overlay={host:{call},commands:{register:(name,summary,handler)=>commands.set(name,handler)}};
  stop=await activate(overlay);await call('acp.ask.settings.set',{enabled:false,archiveAfterDays:3,maxActive:25});
  const ask=await call('acp.session.create',{kind:'ask',makeCurrent:false,title:'Question'});
  const chat=await call('acp.session.create',{title:'Chat'});
  assert.deepEqual((await call('acp.session.list')).sessions.map(s=>s.id),[chat.sessionId]);
  assert.deepEqual((await call('acp.session.list',{kind:'ask'})).sessions.map(s=>s.id),[ask.sessionId]);
  await call('acp.session.archive',{sessionId:ask.sessionId,archived:true});
  await assert.rejects(call('acp.prompt',{sessionId:ask.sessionId,text:'no'}),/恢复归档/);
  assert.equal((await call('acp.session.list',{kind:'ask',archived:true})).sessions.length,1);
  await stop();stop=null;stop=await activate(overlay);
  assert.equal((await call('acp.ask.settings.get')).maxActive,25);assert.equal((await call('acp.ask.settings.get')).enabled,false);
  await call('acp.session.archive',{sessionId:ask.sessionId,archived:false});
  await call('acp.session.configure',{sessionId:ask.sessionId,kind:'chat'});
  assert.equal((await call('acp.session.list')).sessions.length,2);
  assert.equal((await call('acp.session.list',{kind:'ask'})).sessions.length,0);
  const failed=await call('acp.session.create',{kind:'ask',makeCurrent:false});
  await call('acp.prompt',{sessionId:failed.sessionId,text:'Retain failed request for retry'});
  for(let i=0;i<200;i++){
    if((await call('acp.session.list',{kind:'ask'})).sessions[0].status==='error')break;
    await delay(10);
  }
  assert.equal((await call('acp.turn.status',{sessionId:failed.sessionId})).turn.status,'error');
  await call('acp.session.archive',{sessionId:failed.sessionId,archived:true});
  const data=join(dataRoot,'plugins','data','acp');
  const historyPath=join(data,createHash('sha256').update(failed.sessionId).digest('hex')+'.jsonl');
  assert((await stat(historyPath)).size>0);assert.equal((await readdir(join(data,'retry'))).length,1);
  await delay(2);
  const kept=await call('acp.session.create',{kind:'ask',makeCurrent:false});
  await call('acp.session.archive',{sessionId:kept.sessionId,archived:true});
  await call('acp.ask.settings.set',{enabled:true,archiveAfterDays:0,maxActive:0,maxArchived:1});
  assert.equal((await call('acp.ask.cleanup')).deleted,1);
  await assert.rejects(stat(historyPath),{code:'ENOENT'});assert.deepEqual(await readdir(join(data,'retry')),[]);
  assert.equal((await call('acp.session.list',{kind:'ask',archived:true})).sessions[0].id,kept.sessionId);
  console.log('ACP session library passed: migration/restart, 10k keyset paging, lazy histories, bounded cache, protected retention, archive/restore, deletion lock and persisted policy.');
}finally{
  if(stop)await stop();for(const store of stores)if(store.db)await store.close();
  await rm(root,{recursive:true,force:true});
}
