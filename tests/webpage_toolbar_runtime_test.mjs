// Real CEF + Win32 regression, with an isolated profile and guaranteed cleanup.
// node tests/webpage_toolbar_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {spawn, execFileSync} from 'node:child_process';
import {createConnection, createServer as netServer} from 'node:net';
import {createServer} from 'node:http';
import {mkdtemp, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {geometry, corners} from '../plugins/view_editor/geometry.mjs';
import {injectKeys} from './win32_keys.mjs';
const delay=ms=>new Promise(r=>setTimeout(r,ms));
async function command(command,args={}) {
 return new Promise((resolve,reject)=>{
  const socket=createConnection(43127,'127.0.0.1');let data='';
  socket.setTimeout(8000,()=>socket.destroy(Error('command timeout: '+command)));
  socket.on('connect',()=>socket.write(JSON.stringify({command,arguments:args})+'\n'));
  socket.on('error',reject);socket.on('data',chunk=>{data+=chunk;if(!data.includes('\n'))return;
   socket.end();const result=JSON.parse(data.split('\n')[0]);
   result.code?reject(Error(result.error)):resolve(JSON.parse(result.result||'null'));});
 });
}
async function eventually(fn,label,attempts=150) {let last;for(let i=0;i<attempts;i++){try{const v=await fn();if(v)return v;}catch(e){last=e;}await delay(50);}throw Error(label+': '+(last||'timed out'));}
async function connect(match) {
 const page=(await(await fetch('http://127.0.0.1:9222/json')).json()).find(p=>p.url.includes(match));if(!page)throw Error('missing '+match);
 const socket=new WebSocket(page.webSocketDebuggerUrl);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});
 let id=0;const pending=new Map();socket.onmessage=e=>{const m=JSON.parse(e.data);pending.get(m.id)?.(m);pending.delete(m.id);};
 socket.onclose=()=>{for(const reply of pending.values())reply({error:'CDP closed'});pending.clear();};
 const call=(method,params)=>new Promise((resolve,reject)=>{if(socket.readyState!==WebSocket.OPEN)return reject(Error('CDP closed'));const key=++id;const timer=setTimeout(()=>{pending.delete(key);reject(Error('CDP timeout'));},8000);pending.set(key,m=>{clearTimeout(timer);m.error?reject(Error(JSON.stringify(m.error))):resolve(m.result);});socket.send(JSON.stringify({id:key,method,params}));});
 return {close:()=>socket.close(),call,evaluate:async expression=>{const v=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(v.exceptionDetails)throw Error(JSON.stringify(v.exceptionDetails));return v.result.value;}};
}
const pointerSetup=`import ctypes,time\nfrom ctypes import wintypes\nu=ctypes.windll.user32\nu.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))\nu.FindWindowW.argtypes=[ctypes.c_wchar_p,ctypes.c_wchar_p]\nu.FindWindowW.restype=ctypes.c_void_p\nu.ClientToScreen.argtypes=[ctypes.c_void_p,ctypes.POINTER(wintypes.POINT)]\n`;
const pointer=JSON.parse(execFileSync('python',['-c',pointerSetup+'p=wintypes.POINT()\nu.GetCursorPos(ctypes.byref(p))\nprint([p.x,p.y])'],{encoding:'utf8',windowsHide:true}));
async function physicalClick(ui,view,selector) {
 const uv=await ui.evaluate(`(()=>{const r=document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect();return [(r.x+r.width/2)/innerWidth,(r.y+r.height/2)/innerHeight]})()`);
 const g=geometry(await command('overlay.scene.query'),view);
 const p=corners(g),x=p[0][0]+uv[0]*(p[1][0]-p[0][0])+uv[1]*(p[3][0]-p[0][0]),
  y=p[0][1]+uv[0]*(p[1][1]-p[0][1])+uv[1]*(p[3][1]-p[0][1]);
 execFileSync('python',['-c',pointerSetup+`w=u.FindWindowW(None,'Overlay Host')\nassert w\np=wintypes.POINT(${Math.round(x)},${Math.round(y)})\nu.ClientToScreen(w,ctypes.byref(p))\nu.SetCursorPos(p.x,p.y)\ntime.sleep(.1)\nu.mouse_event(2,0,0,0,0)\ntime.sleep(.03)\nu.mouse_event(4,0,0,0,0)`],{windowsHide:true});
}
async function painted(view) {const s=await command('overlay.scene.query');const v=s.views.find(v=>v.id===view);return v?.visible&&v.output&&s.surfaces.find(s=>s.id===v.surface)?.generation>0;}
for(const port of [43127,9222]) {const s=netServer();await new Promise((r,j)=>s.once('error',j).listen(port,'127.0.0.1',r));await new Promise(r=>s.close(r));}
const root=await mkdtemp(join(tmpdir(),'overlay-webpage-toolbar-'));
const server=createServer((req,res)=>{res.setHeader('Content-Type','text/html');res.end(`<!doctype html><style>body{background:#2468ac;color:white;font:22px sans-serif}button,input{font:22px sans-serif;padding:10px}a{display:block;margin:20px}</style><h1>${req.url}</h1><button id="count" onclick="this.textContent=++window.navClicks">0</button><input id="entry"><a href="http://localhost:${server.address().port}/second">Next</a><script>window.navClicks=0;window.navCached=false;addEventListener('pageshow',e=>window.navCached=e.persisted);</script>`);});
await new Promise(r=>server.listen(0,'127.0.0.1',r));
const destination=`http://127.0.0.1:${server.address().port}/first`;
const second=`http://localhost:${server.address().port}/second`;
const exe=resolve(process.argv[2]||'build/overlay_host.exe');
const child=spawn(exe,['--data-dir='+root],{windowsHide:true,stdio:['ignore','pipe','pipe']});
let stderr='';child.stdout.resume();child.stderr.on('data',b=>stderr+=b);
const exited=new Promise(r=>child.once('exit',r));const connections=[];
try {
 await eventually(()=>command('webpage-toolbar.status'),'plugin');
 for(const window of await command('overlay.window.list')) await command('overlay.window.hide',{window:window.window});
 const workspace=(await command('overlay.workspace.list'))[0].id;
 const created=await command('overlay.tab.create',{workspace,url:destination,width:800,height:500});
 const tab=created.tab;
 await command('overlay.tab.pin',{tab,pinned:true,width:800,height:500});
 await command('overlay.tab.placement.update',{tab,position:[0,-40,100],scale:[800,500,1]});
 const bar=await eventually(async()=>{const s=await command('webpage-toolbar.status');if(s.error)throw Error(s.error);return s.toolbars.find(b=>b.tab===tab);},'toolbar');
 const toolbar=await eventually(()=>connect(`webpage_toolbar.html?tab=${tab}`),'toolbar UI');connections.push(toolbar);
 const ui=await eventually(()=>connect(destination),'content UI');connections.push(ui);
 await eventually(()=>painted(bar.view),'toolbar Surface');
 await eventually(()=>toolbar.evaluate(`document.querySelector('#address').value===${JSON.stringify(destination)}`),'address state');
 await command('overlay.focus.set',{view:bar.parent});
 await eventually(()=>painted(bar.parent),'content Surface');
 if(process.env.OVERLAY_TEST_CAPTURE) {
  const points=[...corners(geometry(await command('overlay.scene.query'),bar.view)),...corners(geometry(await command('overlay.scene.query'),bar.parent))];
  const x=Math.floor(Math.min(...points.map(p=>p[0])))-8,y=Math.floor(Math.min(...points.map(p=>p[1])))-8;
  const width=Math.ceil(Math.max(...points.map(p=>p[0])))-x+8,height=Math.ceil(Math.max(...points.map(p=>p[1])))-y+8;
  execFileSync('powershell',['-NoProfile','-Command',`Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition 'using System; using System.Runtime.InteropServices; public static class CaptureDpi { [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr value); }'
[void][CaptureDpi]::SetProcessDpiAwarenessContext([IntPtr](-4))
$bitmap=[System.Drawing.Bitmap]::new(${width},${height})
$graphics=[System.Drawing.Graphics]::FromImage($bitmap)
$graphics.CopyFromScreen(${x},${y},0,0,$bitmap.Size)
$bitmap.Save('G:\\ai\\build\\webpage-toolbar-desktop.png',[System.Drawing.Imaging.ImageFormat]::Png)
$graphics.Dispose(); $bitmap.Dispose()`],{windowsHide:true});
 }
 await physicalClick(ui,bar.parent,'#count');
 await eventually(()=>ui.evaluate('window.navClicks===1'),'initial content click').catch(async error=>{
  console.log(JSON.stringify({bar,focus:await command('overlay.focus.get'),geometry:geometry(await command('overlay.scene.query'),bar.parent),dom:await ui.evaluate('({width:innerWidth,height:innerHeight,rect:document.querySelector("#count").getBoundingClientRect().toJSON(),clicks:window.navClicks,visibility:document.visibilityState})')}));throw error;
 });
 await toolbar.evaluate('window.pointerTrace=[];document.addEventListener("pointerdown",e=>pointerTrace.push({id:e.target.id,x:e.clientX,y:e.clientY}),true);document.addEventListener("focusin",e=>pointerTrace.push({focus:e.target.id}),true);document.addEventListener("focusout",e=>pointerTrace.push({blur:e.target.id}),true)');
 await physicalClick(toolbar,bar.view,'#address');
 await eventually(()=>toolbar.evaluate('document.activeElement.id==="address"'),'address focus').catch(async error=>{
  console.log(JSON.stringify({focus:await command('overlay.focus.get'),barGeometry:geometry(await command('overlay.scene.query'),bar.view),barDom:await toolbar.evaluate('({width:innerWidth,height:innerHeight,rect:document.querySelector("#address").getBoundingClientRect().toJSON(),active:document.activeElement.outerHTML,trace:window.pointerTrace,visibility:document.visibilityState})'),regions:await command('overlay.page.input.regions',{page:bar.page})}));throw error;
 });
 assert.equal((await command('overlay.focus.get')).view,bar.parent,'address must retain owner logical focus');
 await command('fyde_rhythm.mode.set',true);
 await injectKeys([[88,false],[88,true]]);
 await eventually(()=>toolbar.evaluate('document.querySelector("#address").value.toLowerCase()==="x"'),'physical address typing');
 // text.insert follows the same CEF/IME keyboard destination as real typing.
 await injectKeys([[162,false],[65,false],[65,true],[162,true]]);
 await eventually(()=>command('overlay.text.insert',{text:second}),'address text target');
 await eventually(()=>toolbar.evaluate(`document.querySelector('#address').value===${JSON.stringify(second)}`),'address text insert');
 await toolbar.evaluate('document.addEventListener("keydown",e=>pointerTrace.push({key:e.key,code:e.code,composing:e.isComposing}),true)');
 await injectKeys([[13,false],[13,true]]);
 await eventually(()=>ui.evaluate('location.pathname==="/second"'),'Enter navigation').catch(async error=>{
  console.log(JSON.stringify({status:await command('webpage-toolbar.status'),focus:await command('overlay.focus.get'),dom:await toolbar.evaluate('({address:document.querySelector("#address").value,error:document.querySelector("#error").textContent,active:document.activeElement.id,trace:window.pointerTrace})'),url:await ui.evaluate('location.href')}));throw error;
 });
 await eventually(()=>toolbar.evaluate(`document.querySelector('#address').value===${JSON.stringify(second)}`),'URL sync');
 await physicalClick(toolbar,bar.view,'[data-action="back"]');
 await eventually(()=>ui.evaluate('location.pathname==="/first" && window.navCached'),'cached Back');
 await physicalClick(ui,bar.parent,'#count');
 await eventually(()=>ui.evaluate('window.navClicks===2'),'real click after Back');
 await physicalClick(toolbar,bar.view,'[data-action="forward"]');
 await eventually(()=>ui.evaluate('location.pathname==="/second" && window.navCached'),'cached Forward');
 await physicalClick(ui,bar.parent,'#count');await eventually(()=>ui.evaluate('window.navClicks===1'),'real click after Forward');
 await physicalClick(toolbar,bar.view,'[data-action="reload"]');await eventually(()=>ui.evaluate('window.navClicks===0'),'Reload');
 await physicalClick(toolbar,bar.view,'[data-action="home"]');await eventually(()=>ui.evaluate('location.pathname==="/first"'),'original Home');
 console.log('PASS real address typing/Enter, owner focus, cached Back/Forward interaction, reload and original Home');
 await physicalClick(toolbar,bar.view,'#address');
 await eventually(()=>command('overlay.text.insert',{text:second}),'second address text target').catch(async error=>{
  console.log(JSON.stringify({focus:await command('overlay.focus.get'),dom:await toolbar.evaluate('({address:document.querySelector("#address").value,error:document.querySelector("#error").textContent,active:document.activeElement.id,trace:window.pointerTrace,focused:document.hasFocus(),rect:document.querySelector("#address").getBoundingClientRect().toJSON(),w:innerWidth,h:innerHeight})'),status:await command('webpage-toolbar.status')}));throw error;
 });
 await delay(1000);
 assert.equal(await toolbar.evaluate('document.querySelector("#address").value'),second,'poll must preserve draft');
 await physicalClick(toolbar,bar.view,'button[type="submit"]');
 await eventually(()=>ui.evaluate('location.pathname==="/second"'),'Enter button');
 await physicalClick(toolbar,bar.view,'#address');
 await eventually(()=>command('overlay.text.insert',{text:'discard this'}),'Escape text target');
 await injectKeys([[27,false],[27,true]]);
 await eventually(()=>toolbar.evaluate(`document.activeElement.id!=='address' && document.querySelector('#address').value===${JSON.stringify(second)}`),'Escape draft');
 await physicalClick(ui,bar.parent,'#entry');
 await eventually(()=>command('overlay.text.insert',{text:'content input'}),'content text target');
 await eventually(()=>ui.evaluate('document.querySelector("#entry").value==="content input"'),'keyboard restored to content');
 await command('overlay.tab.placement.update',{tab,position:[120,-90,100],scale:[940,550,1]});
 await eventually(async()=>{const p=corners(geometry(await command('overlay.scene.query'),bar.view));return Math.abs(p[1][0]-p[0][0]-940)<1;},'follow resize');
 const resizedBar=corners(geometry(await command('overlay.scene.query'),bar.view));
 assert(Math.abs(resizedBar[3][1]-resizedBar[0][1]-44)<.01,'web toolbar height stays fixed');
 await eventually(()=>toolbar.evaluate('innerWidth===940 && innerHeight===44'),'web toolbar viewport reflow');
 await delay(850);
 await physicalClick(toolbar,bar.view,'[data-action="home"]');await eventually(()=>ui.evaluate('location.pathname==="/first"'),'moved toolbar click');
 const inventory=await command('overlay.runtime.inventory');
 assert.equal(inventory.views.find(v=>v.id===bar.view).canFocus,false);
 await injectKeys([[164,false],[83,false],[83,true]]);
 const switcher=await eventually(async()=>{const s=await command('view-switcher.status');return s.active&&s;},'Alt+S');
 await eventually(()=>painted(switcher.view),'Switcher frame');
 const sw=await eventually(()=>connect('view_switcher/index.html'),'Switcher');connections.push(sw);
 assert(!await sw.evaluate(`!!document.querySelector('[data-view="${bar.view}"]')`),'no auxiliary card');
 await injectKeys([[164,true]]);
 await command('overlay.tab.pin',{tab,pinned:false});
 await eventually(async()=>!(await command('webpage-toolbar.status')).toolbars.some(b=>b.tab===tab),'unpin cleanup');
 await command('overlay.tab.pin',{tab,pinned:true});
 const next=await eventually(async()=> (await command('webpage-toolbar.status')).toolbars.find(b=>b.tab===tab),'repin');
 const nextUi=await eventually(()=>connect(`webpage_toolbar.html?tab=${tab}`),'repin UI');connections.push(nextUi);
 await eventually(()=>painted(next.view),'repin frame');
 await physicalClick(nextUi,next.view,'[data-action="close"]');
 await eventually(async()=>{
  const saved=(await command('overlay.workspace.list')).flatMap(w=>w.tabs).find(t=>t.id===tab);
  return saved && !saved.pinned && saved.page===created.page;
 },'Close View keeps browser tab and Page');
 await eventually(async()=>!(await command('webpage-toolbar.status')).toolbars.some(b=>b.tab===tab),'Close View removes toolbar');
 const afterClose=await command('overlay.runtime.inventory');
 assert(afterClose.pages.some(p=>p.id===created.page),'browser Page must survive View close');
 assert(!afterClose.pages.some(p=>p.id===next.page),'toolbar Page must be cleaned up');
 await command('overlay.tab.pin',{tab,pinned:true});
 await eventually(async()=> (await command('webpage-toolbar.status')).toolbars.some(b=>b.tab===tab),'reopen View');
 assert.equal((await command('overlay.workspace.list')).flatMap(w=>w.tabs).find(t=>t.id===tab)?.page,created.page,'reopened View uses the same Page');
 console.log('PASS Enter button, draft/Escape, keyboard return, move/resize, Switcher, unpin/repin and View close/reopen');
} finally {
 await injectKeys([[164,true],[162,true],[160,true]]);
 execFileSync('python',['-c',pointerSetup+`u.mouse_event(4,0,0,0,0)\nu.SetCursorPos(${pointer[0]},${pointer[1]})`],{windowsHide:true});
 for(const c of connections)c.close();server.close();
 await writeFile(join(root,'host.stderr.log'),stderr);
 try{await command('overlay.shutdown');}catch{}
 const timer=setTimeout(()=>child.kill(),5000);await exited;clearTimeout(timer);
 console.log('Profile:',root);
}
