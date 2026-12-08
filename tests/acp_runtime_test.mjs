// Real host + CEF + managed ACP process + independent MCP client. No production
// profile, credentials, installed Agent, or external service is used.
// node tests/acp_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {createServer} from 'node:net';
import {createInterface} from 'node:readline';
import {mkdtemp,writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../plugins/mcp_gateway/host-client.mjs';
import {isInputMethodCommand} from '../plugins/mcp_gateway/tools.mjs';
import {defaultDelivery} from '../plugins/clipboard_actions/defaults.mjs';

const exe=resolve(process.argv[2] || 'build/overlay_host.exe');
const root=await mkdtemp(join(tmpdir(),'overlay-acp-runtime-'));
let host,exited,client,stderr='',launch=0,mcp,mcpExited;
const sockets=new Set();
const required=['workspace-manager','view-switcher','view-editor','markdown-container','mcp-gateway','acp'];
async function eventually(action,label,timeout=20000) {
  let last;
  const deadline=Date.now()+timeout;
  while(Date.now()<deadline) {
    if(host?.exitCode!==null && host?.exitCode!==undefined) throw Error(`host exited ${host.exitCode}: ${stderr}`);
    try {const value=await action();if(value)return value;last=undefined;} catch(error) {last=error;}
    await delay(75);
  }
  throw Error(`${label}: ${last || 'timed out'}\n${stderr}`);
}
async function command(name,args={}) {
  const reply=await client.request(name,args);
  if(reply.code)throw Error(`${name}: ${reply.error}`);
  return JSON.parse(reply.result || 'null');
}
async function commandSchemas() {
  const registered=await command('overlay.commands.list');
  const covered=registered.filter(item=>!isInputMethodCommand(item));
  for(const item of covered) {
    assert(item.inputSchema && Object.keys(item.inputSchema).length, `${item.name} has no owner-declared schema`);
  }
  const byName=new Map(registered.map(item=>[item.name,item]));
  assert.equal(byName.get('system.screenshot').owner,'system');
  assert.equal(byName.get('markdown-container.show').owner,'markdown-container');
  assert.equal(byName.get('view-editor.open').owner,'view-editor');
  assert.equal(byName.get('overlay.manager.open').owner,'workspace-manager');
  assert.equal(byName.get('overlay.view.state.bind').owner,'host');
  assert.equal(byName.get('overlay.view.state.bind').inputSchema.properties.view.type,'integer');
  assert.equal(byName.get('overlay.hotkey.default.register').inputSchema.properties.name.type,'string');
  assert(byName.get('markdown-container.show').inputSchema.anyOf.some(item=>item.type==='string'));
  assert(byName.get('markdown-container.autoscroll').inputSchema.anyOf.some(item=>item.type==='boolean'));
  for(const [name,args] of [
    ['overlay.view.state.bind',{}],
    ['overlay.page.event',{page:1,event:'wrong-field'}],
    ['overlay.scene.node.batch',{updates:[{id:1,scale:[1,2]}]}],
    ['overlay.tab.create',{workspace:1}],
    ['system.screenshot',{unexpected:true}],
    ['markdown-container.show',{unexpected:true}],
    ['acp.ask.settings.set',{intervalMinutes:0}],
    ['acp.session.list',{limit:101}],
    ['acp.session.archive',{sessionId:'missing'}],
  ]) {
    const reply=await client.request(name,args);
    assert.equal(reply.code,1,`${name} must reject invalid arguments before executing: ${JSON.stringify(reply)}`);
  }
  await writeFile(join(root,`command-schemas-${launch}.json`),JSON.stringify(registered,null,2));
  console.log(`verified ${covered.length} non-IME owner-declared command schemas`);
}
async function start(all=true) {
  stderr='';++launch;
  host=spawn(exe,['--data-dir='+join(root,'data')],{cwd:root,windowsHide:true,stdio:['ignore','pipe','pipe']});
  exited=new Promise((res,rej)=>{host.once('exit',code=>res(code));host.once('error',rej);});
  host.stdout.resume();host.stderr.on('data',chunk=>stderr+=chunk);
  await eventually(async()=>{const next=new HostClient(43127,1000);try{await next.connect();client=next;return true;}catch(error){next.close();throw error;}},'control server');
  client.timeout=10000;
  if(all) {
    await eventually(async()=>{const list=await command('overlay.script.list');return required.every(id=>list.includes(id)) && (await command('acp.page.ready'));},'all built-in plugins');
    assert.equal(typeof (await command('markdown-container.status')).page,'number');
    const inventory=await command('overlay.runtime.inventory');
    assert(inventory.runtimes.some(item=>item.id==='fyde_rhythm'),'native IME must also load');
    assert(!/plugin not loaded|validation failed|not found in object/.test(stderr),stderr);
    await commandSchemas();
  }
  console.log(`started ${launch}: ${all?'all native/script plugins':'early shutdown fixture'} (pid ${host.pid})`);
}
async function stop() {
  for(const socket of sockets)socket.close();sockets.clear();
  await command('overlay.shutdown');client.close();client=undefined;
  let timer;
  const code=await Promise.race([exited,new Promise((_,reject)=>{timer=setTimeout(()=>reject(Error(`shutdown timeout: ${stderr}`)),15000);})]).finally(()=>clearTimeout(timer));
  assert.equal(code,0,stderr);
  await writeFile(join(root,`host-${launch}.stderr.log`),stderr);
  host=undefined;
}
async function page(url) {
  const target=await eventually(async()=>{
    const targets=await(await fetch('http://127.0.0.1:9222/json')).json();
    return targets.find(target=>target.url.startsWith(url));
  },'CEF target '+url);
  const socket=new WebSocket(target.webSocketDebuggerUrl);sockets.add(socket);
  await new Promise((res,rej)=>{socket.onopen=res;socket.onerror=rej;});
  let next=0;const pending=new Map();
  socket.onmessage=event=>{const value=JSON.parse(event.data);pending.get(value.id)?.(value);pending.delete(value.id);};
  const call=(method,params={})=>new Promise((res,rej)=>{
    const id=++next;
    const timer=setTimeout(()=>{pending.delete(id);rej(Error('CDP timeout: '+method));},8000);
    pending.set(id,value=>{clearTimeout(timer);value.error?rej(Error(JSON.stringify(value.error))):res(value.result);});
    socket.send(JSON.stringify({id,method,params}));
  });
  return {call,async evaluate(expression){const value=await call('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true});if(value.exceptionDetails)throw Error(JSON.stringify(value.exceptionDetails));return value.result.value;}};
}
async function mcpTest(view) {
  const config=await command('mcp.gateway.server.config',{tools:['overlay.view.move','markdown-container.status']});
  mcp=spawn(config.command,config.args,{windowsHide:true,stdio:['pipe','pipe','pipe']});
  mcpExited=new Promise(resolve=>mcp.once('exit',resolve));
  let errors='';mcp.stderr.on('data',chunk=>errors+=chunk);
  let next=0;const pending=new Map();
  createInterface({input:mcp.stdout}).on('line',line=>{const value=JSON.parse(line);pending.get(value.id)?.(value);pending.delete(value.id);});
  const request=(method,params={})=>new Promise((res,rej)=>{
    const id=++next;const timer=setTimeout(()=>rej(Error('MCP timeout: '+errors)),5000);
    pending.set(id,value=>{clearTimeout(timer);res(value);});
    mcp.stdin.write(JSON.stringify({jsonrpc:'2.0',id,method,params})+'\n');
  });
  await request('initialize',{protocolVersion:'2025-06-18',capabilities:{},clientInfo:{name:'runtime-test',version:'1'}});
  const list=(await request('tools/list')).result.tools;
  assert.deepEqual(list.map(tool=>tool.name).sort(),['markdown-container.status','overlay.view.move']);
  assert.equal(list.find(tool=>tool.name==='overlay.view.move').inputSchema.properties.dx.type,'number');
  assert((await request('tools/call',{name:'overlay.view.move',arguments:{view,dx:12,dy:-7}})).result.isError!==true);
  assert.equal((await request('tools/call',{name:'overlay.view.move',arguments:{view,dx:'bad'}})).result.isError,true);
  const rejected=await request('tools/call',{name:'overlay.shutdown',arguments:{}});
  assert(rejected.error || rejected.result?.isError,'unselected commands must be unavailable');
  mcp.stdin.end();await mcpExited;mcp=undefined;
}
try {
  for(const port of [43127,9222]) {const server=createServer();await new Promise((res,rej)=>server.once('error',rej).listen(port,'127.0.0.1',res));await new Promise(res=>server.close(res));}
  await start();
  assert.deepEqual((await command('mcp.gateway.tools.list')).tools,[]);
  const shown=await command('acp.page.show');
  const ui=await page('ovl-plugin://acp/index.html');
  await eventually(()=>ui.evaluate('Boolean(document.querySelector("#input") && window.overlay?.host?.call)'),'ACP page ready');
  assert.equal((await command('overlay.focus.get')).view,shown.view);
  // Exercise a std::runtime_error thrown by a host TU and caught by the CEF TU.
  const rejected=await ui.evaluate(`window.overlay.host.call('overlay.page.complete',{requestId:999999}).then(()=>'',error=>error.message)`);
  assert.match(rejected,/no longer active/);
  await ui.evaluate(`window.overlay.host.__hostCall('[]');window.overlay.host.__hostCall('{"id":"wrong"}');true`);
  assert.match(await ui.evaluate(`window.overlay.host.call('does.not.exist',{}).then(()=>'',error=>error.message)`),/not found|unavailable|allowed/);
  await command('acp.config.set',{command:process.execPath,args:[resolve('tests/fake_acp_agent.mjs')],cwd:root});
  const created=await command('acp.session.create',{title:'Startup streaming regression'});
  assert.deepEqual(created.tools,[]);
  await command('acp.prompt',{text:'**自动启动验证**'});
  await eventually(async()=>{const state=await command('acp.turn.status');if(state.turn?.status==='error')throw Error(JSON.stringify(state));return state.turn?.status==='completed';},'automatic Agent launch and streaming reply');
  const history=await command('acp.session.history');
  assert(history.messages.some(message=>message.content==='你好 **自动启动验证**'));
  await eventually(()=>ui.evaluate('Boolean(document.querySelector("#message-list strong"))'),'streamed Markdown rendering');
  assert.equal(await ui.evaluate('document.querySelector("#error span").textContent'),'');
  const png=await ui.call('Page.captureScreenshot',{format:'png'});
  await writeFile(join(root,'acp-page.png'),Buffer.from(png.data,'base64'));
  await command('overlay.plugin.settings.open',{id:'acp'});
  const settings=await page('ovl-plugin://acp/options.html');
  await eventually(()=>settings.evaluate('Boolean(document.querySelector("input"))'),'ACP settings');
  await command('overlay.plugin.settings.close',{id:'acp'});
  await mcpTest(shown.view);
  await command('acp.ask.settings.set',{enabled:false,maxActive:25});
  const ask=await command('acp.session.create',{kind:'ask',makeCurrent:false,title:'Background Ask persistence'});
  await command('acp.prompt',{sessionId:ask.sessionId,text:'ask persistence',delivery:{...defaultDelivery,context:{tabId:ask.sessionId,title:'Ask follow-up contract'}}});
  await eventually(async()=>{const state=await command('acp.session.list',{kind:'ask'});return state.sessions.find(s=>s.id===ask.sessionId)?.status==='idle';},'background Ask finishes');
  const answerTab=(await command('markdown-container.status')).tabs.find(t=>t.id===ask.sessionId);
  assert.deepEqual(answerTab.controls[0].choices.map(c=>c.label),['详细解释','自定义'],'host validates fixed follow-up templates and completed-answer controls');
  assert.equal(answerTab.status,'completed');assert.equal(answerTab.interaction,null);
  assert.equal((await command('acp.session.list')).sessions.length,1);
  assert.equal((await command('acp.session.current.get')).sessionId,created.sessionId);
  await command('acp.session.archive',{sessionId:ask.sessionId,archived:true});
  assert.equal((await command('acp.session.list',{kind:'ask'})).sessions.length,0);
  assert.equal((await command('acp.session.list',{kind:'ask',archived:true})).sessions[0].id,ask.sessionId);
  await stop();
  await start();
  assert.equal((await command('acp.ask.settings.get')).maxActive,25);
  assert.equal((await command('acp.session.list',{kind:'ask',archived:true})).sessions[0].id,ask.sessionId);
  await command('acp.session.archive',{sessionId:ask.sessionId,archived:false});
  assert((await command('acp.session.history',{sessionId:ask.sessionId})).messages.some(m=>m.content==='你好 ask persistence'));
  await command('acp.session.delete',{sessionId:ask.sessionId});
  assert.equal((await command('acp.session.list',{kind:'ask'})).collection.counts.ask,0);
  assert.equal((await command('acp.session.current.get')).sessionId,created.sessionId);
  assert((await command('acp.session.history')).messages.some(message=>message.content==='你好 **自动启动验证**'));
  await command('acp.prompt',{text:'restart'});
  await eventually(async()=>(await command('acp.turn.status')).turn?.status==='completed','resume Agent after host restart');
  await stop();
  // Quit while built-in loading and renderer host requests are still in flight.
  for(let i=0;i<3;i++){await start(false);await command('overlay.status');await stop();}
  console.log('PASS: cold/restart/early shutdown, ACP page/settings/stream/resume, Ask policy/archive/restore/persistence, bridge errors, selected MCP schema calls');
} finally {
  for(const socket of sockets)socket.close();
  client?.close();mcp?.kill();
  if(host && host.exitCode===null){host.kill();await exited;}
  await writeFile(join(root,'last-host.stderr.log'),stderr);
  console.log('Synthetic data, screenshot, and logs:',root);
}
