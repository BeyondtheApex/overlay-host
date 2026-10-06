import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {mkdir,writeFile,readFile} from 'node:fs/promises';
import {resolve,join} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../../mcp_gateway/host-client.mjs';

const root=resolve(import.meta.dirname,'..'),out=join(root,'results','host-'+Date.now());
await mkdir(out,{recursive:true});
const exe=resolve(root,'../../build/overlay_host.exe');
let host,client,stderr='',exited,measurement,measured;const sockets=[];
async function eventually(fn,label,timeout=25000){
  const deadline=Date.now()+timeout;let last;
  while(Date.now()<deadline){if(host?.exitCode!==null&&host?.exitCode!==undefined)throw Error('Host exited: '+stderr);
    try{const v=await fn();if(v)return v;}catch(e){last=e;}await delay(100);}
  throw Error(label+': '+(last||'timeout'));
}
async function command(name,args={}){
  const reply=await client.request(name,args);if(reply.code)throw Error(name+': '+reply.error);
  return JSON.parse(reply.result||'null');
}
async function page(url){
  const target=await eventually(async()=>{const all=await(await fetch('http://127.0.0.1:9222/json')).json();return all.find(t=>t.url===url);},url);
  const socket=new WebSocket(target.webSocketDebuggerUrl);sockets.push(socket);
  await new Promise((res,rej)=>{socket.onopen=res;socket.onerror=rej;});
  const pending=new Map();let next=0;
  socket.onmessage=e=>{const r=JSON.parse(e.data);pending.get(r.id)?.(r);pending.delete(r.id);};
  const call=(method,params={})=>new Promise((res,rej)=>{
    const id=++next,timer=setTimeout(()=>rej(Error('CDP timeout '+method)),12000);
    pending.set(id,r=>{clearTimeout(timer);r.error?rej(Error(JSON.stringify(r.error))):res(r.result);});
    socket.send(JSON.stringify({id,method,params}));
  });
  return {call,async evaluate(expression){const r=await call('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true});
    if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value;}};
}
try{
  host=spawn(exe,['--data-dir='+join(out,'data')],{cwd:out,windowsHide:true,stdio:['ignore','pipe','pipe']});
  measurement=spawn(join(root,'build/Release/captions_measure.exe'),[String(host.pid),join(out,'performance.json')],{windowsHide:true,stdio:'ignore'});
  measured=new Promise(res=>measurement.once('exit',res));
  exited=new Promise(res=>host.once('exit',res));host.stdout.resume();host.stderr.on('data',c=>stderr+=c);
  await eventually(async()=>{const next=new HostClient(43127,1000);try{await next.connect();client=next;return true;}catch(e){next.close();throw e;}},'control');
  client.timeout=20000;
  await command('overlay.package.link',{source:join(root,'build/package'),id:'live-captions',version:'1.0.0',kind:'native',enable:true});
  await eventually(()=>command('captions.config.get'),'plugin ready');
  const registered=await command('overlay.commands.list');
  assert(registered.filter(c=>c.name.startsWith('captions.')).every(c=>c.inputSchema));
  console.log('Native plugin loaded with command schemas');
  const captions=await page('ovl-plugin://live-captions/web/captions.html');
  await eventually(()=>captions.evaluate("!!window.overlayHostBridge && !document.getElementById('message').textContent"),'caption bridge');
  await captions.evaluate("document.getElementById('settings').click()");
  const settings=await page('ovl-plugin://live-captions/web/settings.html');
  await eventually(()=>settings.evaluate("document.querySelectorAll('.device-row').length>0"),'device settings');
  const inventory=await command('overlay.runtime.inventory');
  const views=inventory.views.filter(v=>v.owner==='live-captions'&&!v.overlayParent);
  assert.equal(views.length,2,JSON.stringify(inventory.views.filter(v=>v.owner==='live-captions')));assert(views.every(v=>v.interactive&&v.canFocus),JSON.stringify(views));
  const focus=await command('overlay.focus.get');assert.equal(focus.owner,'live-captions');assert.equal(focus.domain,'overlay');
  await command('overlay.plugin.settings.close',{id:'live-captions'});
  await command('overlay.plugin.settings.open',{id:'live-captions'});
  assert.equal((await command('overlay.focus.get')).view,focus.view);
  await writeFile(join(out,'views.json'),JSON.stringify({views,focus},null,2));
  await settings.evaluate("document.querySelector('details').open=true;document.getElementById('hotwords').focus()");
  await settings.call('Input.insertText',{text:'测试项目'});
  assert.equal(await settings.evaluate("document.activeElement.id"),'hotwords');
  assert.equal(await settings.evaluate("document.getElementById('hotwords').value"),'测试项目');
  await settings.evaluate("document.getElementById('hotwords').value='';document.getElementById('save').click()");
  await eventually(async()=>((await command('captions.config.get')).hotwords===''),'settings save');
  await settings.evaluate("document.querySelector('main').scrollTop=0");
  await writeFile(join(out,'settings.png'),Buffer.from((await settings.call('Page.captureScreenshot')).data,'base64'));
  console.log('Two interactive Overlay Views, focus and settings inputs verified');
  await delay(5000);
  const audio=process.argv[2]||'C:/Users/kaiwe/Documents/Codex/2026-10-04/new-chat/research/audio';
  await command('captions.replay',{files:[join(audio,'chinese-public.wav'),join(audio,'ami-60s.wav')]});
  const progress=[];let first=0;
  await eventually(async()=>{const s=await command('captions.snapshot');if(s.status.phase==='error')throw Error(s.status.error);
    if(s.items.length&&!first){first=Date.now();console.log('First real transcript arrived');}
    progress.push({at:Date.now(),phase:s.status.phase,items:s.items.length,streams:s.status.streams});
    return s.status.phase==='stopped';},'parallel real-time replay',110000);
  const final=await command('captions.snapshot');
  assert(final.items.length>3);assert.equal(new Set(final.items.map(i=>i.stream)).size,2);
  assert(final.status.streams.every(s=>s.receivedFrames>0&&s.rejectedFrames===0&&s.receivedFrames===s.processedFrames),JSON.stringify(final.status));
  assert(final.items.every(i=>i.flags&1),'all accepted text must finalize');
  await eventually(async()=>{
    const rendered=await captions.evaluate("Array.from(document.querySelectorAll('.utterance')).map(n=>({key:n.dataset.key,text:Array.from(n.querySelectorAll('.words')).map(s=>s.textContent).join('')}))");
    return rendered.length===final.items.length&&rendered.every(r=>final.items.find(i=>i.key===r.key)?.text===r.text);
  },'DOM text equals complete native transcript');
  const exportJSON=await command('captions.export',{format:'json'});
  const exported=JSON.parse(await readFile(exportJSON.path,'utf8'));
  assert.equal(exported.utterances.length,final.items.length);
  for(const format of ['txt','srt'])assert((await readFile((await command('captions.export',{format})).path,'utf8')).length>20);
  await writeFile(join(out,'captions.png'),Buffer.from((await captions.call('Page.captureScreenshot')).data,'base64'));
  await writeFile(join(out,'transcript.json'),JSON.stringify(final,null,2));
  await writeFile(join(out,'progress.json'),JSON.stringify(progress,null,2));
  console.log('Parallel Chinese/English replay, zero rejected frames, exact DOM text, all exports verified');
  const firstSpeaker=final.items.flatMap(i=>i.tokens.filter(t=>t.speaker>0).map(t=>({key:i.stream+':'+t.speaker}))).at(0);
  assert(firstSpeaker);await command('captions.speaker.rename',{...firstSpeaker,name:'测试讲话人'});
  await eventually(async()=>(await command('captions.status')).speakerNames[firstSpeaker.key]==='测试讲话人','speaker rename');
  const before=final.cursor;await command('captions.clear');assert((await command('captions.snapshot',{after:before})).reset);
  const devices=await command('captions.devices');
  const selected=[devices.find(d=>d.kind===1&&d.isDefault)||devices.find(d=>d.kind===1),devices.find(d=>d.kind===2&&d.isDefault)||devices.find(d=>d.kind===2)].filter(Boolean).map(({id,kind,label})=>({id,kind,label}));
  assert.equal(selected.length,2);
  await command('captions.config.set',{config:{devices:selected,saveTranscript:false}});
  await command('captions.start');
  await eventually(async()=>{const s=await command('captions.snapshot');if(s.status.phase==='error')throw Error(s.status.error);return s.status.phase==='running';},'real capture startup',45000);
  await delay(2200);await command('captions.stop');
  await eventually(async()=>((await command('captions.snapshot')).status.phase==='stopped'),'capture drain',30000);
  const capture=(await command('captions.snapshot')).status;
  assert.equal(capture.streams.length,2);
  assert(capture.streams.every(s=>s.receivedFrames>0&&s.rejectedFrames===0),JSON.stringify(capture));
  await writeFile(join(out,'device-capture.json'),JSON.stringify(capture,null,2));
  await command('captions.clear');
  await command('captions.config.set',{config:{saveTranscript:true}});
  await command('overlay.package.disable',{id:'live-captions'});
  assert(!(await command('overlay.commands.list')).some(c=>c.name==='captions.start'));
  await command('overlay.package.enable',{id:'live-captions'});
  const reloaded=await eventually(()=>command('captions.config.get'),'reload');
  assert.deepEqual(reloaded.devices,selected);
  for(let cycle=0;cycle<3;cycle++){
    await command('captions.replay',{files:[join(audio,'chinese-public.wav')]});
    await eventually(async()=>{const s=await command('captions.status');if(s.phase==='error')throw Error(s.error);return s.phase==='running';},'reloaded model startup',45000);
    await delay(500);await command('captions.stop');
    await eventually(async()=>((await command('captions.status')).phase==='stopped'),'reloaded model drain',30000);
    await command('overlay.package.disable',{id:'live-captions'});
    await command('overlay.package.enable',{id:'live-captions'});
    assert.equal((await command('captions.status')).phase,'idle');
  }
  await delay(5000);
  console.log('Microphone + speaker capture, draining, unload and persisted config reload verified');
  await writeFile(join(out,'PASS.txt'),'Host integration passed\n');
}finally{
  for(const socket of sockets)socket.close();
  if(client){try{await command('overlay.shutdown');}catch{}client.close();}
  if(host&&host.exitCode===null){await Promise.race([exited,delay(20000)]);if(host.exitCode===null)host.kill();}
  if(measured)await Promise.race([measured,delay(5000)]);
  await writeFile(join(out,'host.stderr.log'),stderr);
  console.log('Artifacts: '+out);
}
