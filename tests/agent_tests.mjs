import assert from 'node:assert/strict';
import {mkdtemp,rm,readFile,writeFile,mkdir} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {spawn} from 'node:child_process';
import net from 'node:net';
import {fileURLToPath} from 'node:url';
import {activate} from '../plugins/acp/plugin.mjs';
import {AcpConnection} from '../plugins/acp/connection.mjs';
import {appendBlocks,visibleRange} from '../plugins/acp/blocks.mjs';
import {SessionStore} from '../plugins/acp/store.mjs';
import {toolDescription,commandArguments} from '../plugins/mcp_gateway/tools.mjs';
const root=resolve(fileURLToPath(new URL('..',import.meta.url)));
const delay=ms=>new Promise(resolve=>setTimeout(resolve,ms));
async function until(fn){for(let i=0;i<300;i++){const value=await fn();if(value)return value;await delay(10);}throw new Error('condition timed out');}
const directory=await mkdtemp(join(tmpdir(),'overlay-agent-test-'));
const commands=new Map(),events=[];let pageCounter=0;
const overlay={commands:{register(name,summary,handler,options){
  assert(options?.inputSchema && Object.keys(options.inputSchema).length, `${name} must declare its own input schema`);
  commands.set(name,handler);
}},host:{async call(name,args){
  if(name==='overlay.profile.list')return {databasePath:join(directory,'profile.db')};
  if(name==='overlay.plugin.settings.register')return {};
  if(name==='overlay.scene.outputs.list')return [{id:1,kind:'desktop.overlay',width:1920,height:1080}];
  if(name==='overlay.page.create')return {page:++pageCounter,view:pageCounter};
  if(name==='overlay.page.event'){events.push(args);return {};}
  if(name==='mcp.gateway.server.config')return {name:'overlay',command:'node',args:args.tools,env:[]};
  if(name.startsWith('overlay.'))return {};
  throw new Error('unexpected host reentry: '+name);
}}};
const call=(name,args={})=>commands.get(name)(args);
let stop;
try {
  const unionCommand={name:'test.union',inputSchema:{anyOf:[{type:'object',properties:{markdown:{type:'string'}}},{type:'string'}]}};
  assert.equal(toolDescription(unionCommand).inputSchema.type,'object');
  assert.deepEqual(toolDescription(unionCommand).inputSchema.properties.value,unionCommand.inputSchema);
  assert.equal(commandArguments(unionCommand,{value:'# Heading'}),'# Heading');
  assert.deepEqual(commandArguments(unionCommand,{value:{markdown:'# Heading'}}),{markdown:'# Heading'});
  assert.throws(()=>commandArguments(unionCommand,{}),/value/);
  assert.throws(()=>commandArguments(unionCommand,{value:'a',unexpected:1}),/value/);
  const boolCommand={inputSchema:{type:'boolean'}};
  assert.equal(commandArguments(boolCommand,{value:false}),false);
  assert.equal(commandArguments(boolCommand,{value:'invalid'}),'invalid','host schema must reject strings, never coerce them to true');
  stop=await activate(overlay);
  await call('acp.config.set',{command:process.execPath,args:[join(root,'tests/fake_acp_agent.mjs')],cwd:directory,requestTimeoutMs:1000,turnTimeoutMs:2000});
  await call('acp.page.show');
  assert.equal(events.length,0,'do not send events before CEF document readiness');
  assert.equal(call('acp.page.ready').error,'');
  const a=call('acp.session.create',{id:'a',tools:['overlay.view.move']});
  call('acp.session.create',{id:'b',makeCurrent:false});
  const result=call('acp.prompt',{sessionId:'a',text:'hello'});
  assert.equal(result.status,'accepted');assert.ok(result.turnId);assert.equal(typeof result.then,'undefined');
  assert.throws(()=>call('acp.prompt',{sessionId:'a',text:'overlap'}),/busy/);
  call('acp.prompt',{sessionId:'b',text:'world'});
  await until(()=>call('acp.turn.status',{sessionId:'a'}).turn.status==='completed' && call('acp.turn.status',{sessionId:'b'}).turn.status==='completed');
  assert.equal(call('acp.session.current.get').sessionId,'a');
  assert.equal(call('acp.session.history',{sessionId:'a'}).messages.at(-1).content,'你好 hello');
  assert.equal(call('acp.session.history',{sessionId:'b'}).messages.at(-1).content,'你好 world');
  assert.ok(events.some(event=>event.method==='acp.delta' && event.payload.sessionId==='a'));
  assert.ok(events.some(event=>event.method==='acp.delta' && event.payload.sessionId==='b'));
  assert.ok(events.filter(event=>event.method==='acp.state').every(event=>event.payload.sessions.every(session=>!('messages' in session))));
  call('acp.prompt',{sessionId:'a',text:'permission'});
  const permission=await until(()=>call('acp.page.ready').permissions[0]);
  assert.equal(call('acp.turn.status',{sessionId:'a'}).turn.status,'running');
  assert.throws(()=>call('acp.permission.respond',{requestId:permission.id,optionId:'invented'}),/offered/);
  call('acp.permission.respond',{requestId:permission.id,optionId:'yes'});
  await until(()=>call('acp.turn.status',{sessionId:'a'}).turn.status==='completed');
  call('acp.prompt',{sessionId:'a',text:'hang'});await delay(60);
  assert.equal(call('acp.session.cancel',{sessionId:'a'}).canceled,true);
  await until(()=>call('acp.turn.status',{sessionId:'a'}).turn.status==='cancelled');
  call('acp.prompt',{sessionId:'a',text:'exit'});
  await until(()=>call('acp.turn.status',{sessionId:'a'}).turn.status==='error');
  call('acp.prompt',{sessionId:'a',text:'after-exit'});
  await until(()=>call('acp.turn.status',{sessionId:'a'}).turn.status==='completed');
  await stop();stop=await activate(overlay);
  assert.deepEqual(call('acp.session.list').sessions.find(session=>session.id==='a').tools,['overlay.view.move']);
  call('acp.prompt',{sessionId:'a',text:'after-restart'});
  await until(()=>call('acp.turn.status',{sessionId:'a'}).turn.status==='completed');
  assert.equal(call('acp.session.history',{sessionId:'a'}).messages.at(-1).content,'你好 after-restart');
  await call('acp.config.set',{turnTimeoutMs:100});
  call('acp.prompt',{sessionId:'a',text:'hang'});
  await until(()=>call('acp.turn.status',{sessionId:'a'}).turn.status==='error');
  assert.match(call('acp.turn.status',{sessionId:'a'}).turn.error,/timed out/);
  await call('acp.config.set',{command:join(directory,'missing-agent.exe')});
  call('acp.prompt',{newSession:true,text:'fail'});
  await until(()=>call('acp.turn.status').turn.status==='error');
  await call('acp.session.delete',{sessionId:'b'});
  call('acp.session.create',{id:'b',makeCurrent:false});
  assert.equal(call('acp.session.history',{sessionId:'b'}).messages.length,0);
  await stop();stop=null;
  const storeDir=join(directory,'history');await mkdir(storeDir);
  await writeFile(join(storeDir,'sessions.json'),JSON.stringify({current:'legacy',sessions:[{id:'legacy',messages:Array.from({length:250},(_,i)=>({role:'user',content:'message '+i}))}]}));
  const store=new SessionStore(storeDir),loaded=await store.load();assert.equal(loaded.sessions[0].messages.length,250);
  await store.save(new Map(loaded.sessions.map(session=>[session.id,session])),'legacy');
  await store.close();const restoredStore=new SessionStore(storeDir);assert.equal((await restoredStore.load()).sessions[0].messages.length,250);await restoredStore.close();
  const closed=new AcpConnection({},()=>{},()=>{});closed.close();await assert.rejects(closed.request('test',{}),/closed/);
  const blocks=[];appendBlocks(blocks,'**hello**\n\n'+'x'.repeat(100000),'assistant','m');assert.ok(blocks.every(block=>block.text.length<=4096));
  const offsets=Array.from({length:1001},(_,i)=>i*50);assert.equal(visibleRange(offsets,0,500)[0],0);assert.ok(visibleRange(offsets,20000,500)[0]>300);
  const sockets=new Set(),seenIds=new Set();
  const server=net.createServer(socket=>{sockets.add(socket);socket.setEncoding('utf8');let buffer='';socket.on('data',data=>{buffer+=data;let at;while((at=buffer.indexOf('\n'))>=0){const request=JSON.parse(buffer.slice(0,at));buffer=buffer.slice(at+1);assert.ok(!seenIds.has(request.requestId));seenIds.add(request.requestId);
    const result=request.command==='overlay.commands.list'?[{name:'test.array',summary:'test',inputSchema:{type:'object'},outputSchema:null},{name:'test.secret',inputSchema:{type:'object'}}]:[1,2];
    // Match legacy host: deliberately omit requestId.
    socket.write(JSON.stringify({code:0,result:JSON.stringify(result),error:''})+'\n');
  } });});
  await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
  try{
    for(let iteration=0;iteration<2;iteration++){
      const child=spawn(process.execPath,[join(root,'plugins/mcp_gateway/server.mjs'),'--port',String(server.address().port),'--tools','test.array']);
      const replies=new Map();let buffer='';child.stdout.setEncoding('utf8');child.stdout.on('data',data=>{buffer+=data;let at;while((at=buffer.indexOf('\n'))>=0){const reply=JSON.parse(buffer.slice(0,at));buffer=buffer.slice(at+1);replies.set(reply.id,reply);}});
      const request=async(id,method,params={})=>{child.stdin.write(JSON.stringify({jsonrpc:'2.0',id,method,params})+'\n');return until(()=>replies.get(id));};
      try{
        await request(1,'initialize');const list=await request(2,'tools/list');assert.deepEqual(list.result.tools.map(tool=>tool.name),['test.array']);assert.ok(!('outputSchema' in list.result.tools[0]));
        const result=await request(3,'tools/call',{name:'test.array',arguments:{}});assert.deepEqual(result.result.structuredContent,{value:[1,2]});
        assert.ok((await request(4,'tools/call',{name:'test.secret'})).error);
        child.stdin.end();await new Promise(resolve=>child.once('exit',resolve));
      }finally{child.kill();}
    }
  }finally{for(const socket of sockets)socket.destroy();await new Promise(resolve=>server.close(resolve));}
  console.log('ACP/MCP behavior tests passed: concurrency, UTF-8, permissions, cancellation, crash/restart, persistence, selection and transport.');
}finally{await stop?.();await rm(directory,{recursive:true,force:true});}
