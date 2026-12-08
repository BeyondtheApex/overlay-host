// Opt-in real CEF popup regression. Uses a fresh profile and requires free ports.
// node tests/popup_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {installPageFixture, fixtureId, fixtureUrl} from './runtime_page_fixture.mjs';
import {spawn} from 'node:child_process';
import {execFileSync} from 'node:child_process';
import {createServer} from 'node:net';
import {mkdtemp,writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {createConnection} from 'node:net';
async function command(command,args={}){return new Promise((resolve,reject)=>{const s=createConnection(43127,'127.0.0.1');let text='';s.on('connect',()=>s.write(JSON.stringify({command,arguments:args})+'\n'));s.on('error',reject);s.on('data',chunk=>{text+=chunk;if(text.includes('\n')){s.end();const v=JSON.parse(text.split('\n')[0]);if(v.code)reject(new Error(JSON.stringify(v)));else resolve(JSON.parse(v.result||'null'));}});});}
async function connect(match){const targets=await(await fetch('http://127.0.0.1:9222/json')).json();const target=targets.find(t=>t.url.includes(match));if(!target)throw Error('Missing target '+match);const ws=new WebSocket(target.webSocketDebuggerUrl);await new Promise(r=>ws.onopen=r);let id=0;const pending=new Map();const events=[];ws.onmessage=e=>{const v=JSON.parse(e.data);if(v.id){pending.get(v.id)?.(v);pending.delete(v.id);}else events.push(v);};const call=(method,params={})=>new Promise((r,reject)=>{const next=++id;const timer=setTimeout(()=>reject(Error('Timeout '+method)),10000);pending.set(next,v=>{clearTimeout(timer);v.error?reject(Error(JSON.stringify(v.error))):r(v.result);});ws.send(JSON.stringify({id:next,method,params}));});return {call,events,close:()=>ws.close(),evaluate:async expression=>{const r=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value;}};}
const delay=ms=>new Promise(r=>setTimeout(r,ms));

for (const port of [43127,9222]) {
 const server=createServer();
 await new Promise((resolve,reject)=>server.once('error',reject).listen(port,'127.0.0.1',resolve));
 await new Promise(resolve=>server.close(resolve));
}
const root=await mkdtemp(join(tmpdir(),'overlay-popup-test-'));
const child=spawn(resolve(process.argv[2]||'build/overlay_host.exe'),['--data-dir='+root],{windowsHide:true,stdio:['ignore','pipe','pipe']});
let stderr=''; child.stdout.resume(); child.stderr.on('data',data=>{stderr+=data;});
const exited=new Promise(resolve=>child.once('exit',resolve));
const connections=[];
async function eventually(action) {
 const end=Date.now()+15000;
 while(Date.now()<end) {try{const result=await action();if(result)return result;}catch{} await delay(100);}
 throw Error('Timed out waiting for popup frame');
}
try {
 await eventually(async()=> (await command('overlay.profile.list')).dataRoot===root);
 await eventually(async()=> (await command('overlay.plugin.pages.list')).some(p=>p.owner==='fyde_rhythm'&&p.runtime==='running'));
 await eventually(async()=>{
   const owners=new Set((await command('overlay.runtime.inventory')).pages.map(page=>page.owner));
   return ['workspace-manager','fyde_rhythm'].every(owner=>owners.has(owner));
 });
 await installPageFixture(command, root);
 const baseline=await command('overlay.runtime.inventory');
 const baselineScene=await command('overlay.scene.query');
  const created=await command('overlay.page.create',{url:'about:blank#resize-test',width:180,height:90});
 const independent=(await command('overlay.runtime.inventory')).pages.find(page=>page.id===created.page);
 assert(independent&&independent.category==='independent'&&independent.canClose);
 const unboundView=(await command('overlay.runtime.inventory')).views.find(view=>view.page===created.page);
 assert(unboundView&&!unboundView.canTransform&&!unboundView.canHide);
 const desktop=baselineScene.outputs.find(output=>output.kind==='desktop.overlay');
 assert(desktop);
  await command('overlay.page.attach',{page:created.page,output:desktop.id,width:180,height:90});
  const independentBrowser=await eventually(()=>connect('about:blank#resize-test'));connections.push(independentBrowser);
  await eventually(()=>independentBrowser.evaluate('innerWidth===180&&innerHeight===90'));
  const independentView=(await command('overlay.runtime.inventory')).views.find(view=>view.page===created.page);
  assert(independentView&&independentView.canTransform&&independentView.canHide);
  const resizedTransform=independentView.transform.slice();resizedTransform[0]=240;resizedTransform[5]=120;
  await command('overlay.runtime.view.transform',{view:independentView.id,matrix:resizedTransform});
  await eventually(()=>independentBrowser.evaluate('innerWidth===240&&innerHeight===120'));
  const moved=resizedTransform.slice();moved[12]=77;
 await command('overlay.runtime.view.transform',{view:independentView.id,matrix:moved});
 assert.equal((await command('overlay.scene.query')).nodes.find(node=>node.id===independentView.node).matrix[12],77);
 await command('overlay.page.destroy',{page:created.page});
 await eventually(async()=>{
   const current=await command('overlay.runtime.inventory');
   const scene=await command('overlay.scene.query');
   return !current.pages.some(page=>page.id===created.page)&&
     !current.views.some(view=>view.id===independentView.id)&&
     !scene.nodes.some(node=>node.id===independentView.node)&&
     !scene.surfaces.some(surface=>surface.id===created.surface);
 });
 const local=await command('overlay.service.start',{name:'inventory-worker',commandLine:'cmd.exe /d /s /c "ping -n 20 127.0.0.1 >nul"'});
 const worker=(await command('overlay.runtime.inventory')).runtimes.find(item=>item.kind==='local-process'&&item.id===local.service);
 assert(worker&&worker.state==='running'&&worker.pages.length===0);
 await command('overlay.service.stop',{id:local.service});
 await command('overlay.plugin.settings.open',{id:'fyde_rhythm'});
 const settings=await eventually(()=>connect('options.html'));connections.push(settings);
 const before=(await(await fetch('http://127.0.0.1:9222/json')).json()).length;
 await command('overlay.plugin.settings.open',{id:'fyde_rhythm'});
 assert.equal((await(await fetch('http://127.0.0.1:9222/json')).json()).length,before);
 assert.equal((await command('overlay.plugin.pages.list')).filter(x=>x.owner==='fyde_rhythm').length,1);
 const inventory=await command('overlay.runtime.inventory');
 const runtime=inventory.runtimes.find(item=>item.id==='fyde_rhythm');
 assert.equal(runtime.pages.length,2,'one plugin runtime must own candidate and settings Pages');
 const settingsPage=inventory.pages.find(page=>page.category==='settings'&&page.owner==='fyde_rhythm');
 assert(settingsPage&&settingsPage.viewIds.length===1);
 await command('overlay.plugin.settings.close',{id:'fyde_rhythm'});
 await eventually(async()=>{
   const current=await command('overlay.runtime.inventory');
   return current.pages.length===baseline.pages.length&&current.views.length===baseline.views.length&&
     current.runtimes.find(item=>item.id==='fyde_rhythm')?.pages.length===1;
 });
 await command('overlay.plugin.settings.open',{id:'fyde_rhythm'});
 const reopened=(await command('overlay.runtime.inventory')).pages.find(page=>page.category==='settings'&&page.owner==='fyde_rhythm');
 assert(reopened?.presentation?.window);
 await command('overlay.window.close',{window:reopened.presentation.window});
 await eventually(async()=>{
   const current=await command('overlay.runtime.inventory');
   return !current.pages.some(page=>page.id===reopened.id)&&
     current.runtimes.find(item=>item.id==='fyde_rhythm')?.pages.length===1;
 });
 const fixture=await connect(fixtureUrl);connections.push(fixture);
 for(const [page,selector] of [[fixture,'select']]) {
  console.log('Testing',selector);
  const point=await page.evaluate(`(()=>{const r=document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
  for(let i=0;i<12;i++) {
   await page.call('Input.dispatchKeyEvent',{type:'keyDown',key:'Escape',windowsVirtualKeyCode:27});
   await page.call('Input.dispatchKeyEvent',{type:'keyUp',key:'Escape',windowsVirtualKeyCode:27});
   await delay(50);
   const previous=await command('overlay.scene.query');
   execFileSync('python',['-c',`
import ctypes
u=ctypes.windll.user32
u.FindWindowW.argtypes=[ctypes.c_wchar_p,ctypes.c_wchar_p]
u.FindWindowW.restype=ctypes.c_void_p
u.SendMessageW.argtypes=[ctypes.c_void_p,ctypes.c_uint,ctypes.c_size_t,ctypes.c_ssize_t]
w=u.FindWindowW(None,'Overlay Host')
assert w
x,y=${Math.round(point.x+640)},${Math.round(point.y+360)}
u.SendMessageW(w,0x201,1,x|(y<<16));u.SendMessageW(w,0x202,0,x|(y<<16))
`]);
   await eventually(async()=>{
    const s=await command('overlay.scene.query');
    return s.views.some(v=>v.visible&&v.topmost&&s.surfaces.some(x=>x.id===v.surface&&x.source==='cef.popup'&&
     x.generation>(previous.surfaces.find(p=>p.id===x.id)?.generation||0)));
   });
   console.log('Paint',i+1);
  }
  await page.call('Input.dispatchKeyEvent',{type:'keyDown',key:'Escape',windowsVirtualKeyCode:27});
 }
 assert(!stderr.includes('CEF surface import failed'),stderr);
 const fixturePageId=baseline.pages.find(page=>page.owner===fixtureId)?.id;
 const fixtureSurface=baseline.views.find(view=>view.page===fixturePageId)?.surface;
 assert(fixturePageId&&fixtureSurface);
 fixture.close();
 await command('overlay.package.stop',{id:fixtureId});
 await eventually(async()=>{
   const current=await command('overlay.runtime.inventory');
   const scene=await command('overlay.scene.query');
   return !current.runtimes.some(item=>item.id===fixtureId && item.state==='running')&&
     !current.pages.some(page=>page.id===fixturePageId)&&
     !scene.surfaces.some(surface=>surface.id===fixtureSurface||surface.source==='cef.popup');
 });
 console.log('PASS: settings and plugin cleanup, multi-Page runtime, 12 popup paint cycles');
} finally {
 for(const c of connections)c.close();
 await writeFile(join(root,'host.stderr.log'),stderr);
 try{await command('overlay.shutdown');}catch{}
 const timer=setTimeout(()=>child.kill(),10000);
 await exited;clearTimeout(timer);
 console.log('Profile:',root);
}
