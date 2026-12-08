// Opt-in real Win32 hook + CEF compositor regression. Uses an isolated data root.
// node tests/switcher_popup_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {installPageFixture, fixtureId, fixtureUrl} from './runtime_page_fixture.mjs';
import {spawn,execFileSync} from 'node:child_process';
import {createConnection,createServer} from 'node:net';
import {mkdtemp,writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {injectKeys as inject} from './win32_keys.mjs';
const delay=ms=>new Promise(r=>setTimeout(r,ms));
async function command(command,args={}) {
 return new Promise((resolve,reject)=>{
  const socket=createConnection(43127,'127.0.0.1');let data='';
  socket.setTimeout(8000,()=>socket.destroy(Error('command timeout: '+command)));
  socket.on('connect',()=>socket.write(JSON.stringify({command,arguments:args})+'\n'));
  socket.on('error',reject);socket.on('data',chunk=>{data+=chunk;if(!data.includes('\n'))return;
   socket.end();const result=JSON.parse(data.split('\n')[0]);
   result.code?reject(Error(JSON.stringify(result))):resolve(JSON.parse(result.result||'null'));});
 });
}
async function eventually(fn,label) {let last;for(let i=0;i<150;i++){try{const value=await fn();if(value)return value;}catch(e){last=e;}await delay(50);}throw Error(label+': '+(last||'timed out'));}
async function connect(match) {
 const page=(await(await fetch('http://127.0.0.1:9222/json')).json()).find(p=>p.url.includes(match));if(!page)throw Error('missing '+match);
 const socket=new WebSocket(page.webSocketDebuggerUrl);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});
 let id=0;const pending=new Map();socket.onmessage=e=>{const m=JSON.parse(e.data);if(m.id){pending.get(m.id)?.(m);pending.delete(m.id);}};
 const call=(method,params)=>new Promise((resolve,reject)=>{const key=++id;const timer=setTimeout(()=>reject(Error('CDP timeout')),8000);pending.set(key,m=>{clearTimeout(timer);m.error?reject(Error(JSON.stringify(m.error))):resolve(m.result);});socket.send(JSON.stringify({id:key,method,params}));});
 return {close:()=>socket.close(),evaluate:async expression=>{const v=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(v.exceptionDetails)throw Error(JSON.stringify(v.exceptionDetails));return v.result.value;}};
}
const pointerSetup = `import ctypes,time\nfrom ctypes import wintypes\nu=ctypes.windll.user32\nu.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))\nu.FindWindowW.argtypes=[ctypes.c_wchar_p,ctypes.c_wchar_p]\nu.FindWindowW.restype=ctypes.c_void_p\nu.ClientToScreen.argtypes=[ctypes.c_void_p,ctypes.POINTER(wintypes.POINT)]\n`;
const pointer = JSON.parse(execFileSync('python',['-c',pointerSetup+`p=wintypes.POINT()\nu.GetCursorPos(ctypes.byref(p))\nprint([p.x,p.y])`],{encoding:'utf8'}));
// Let the host process the move and its DOM passthrough policy before pressing.
function mouse(x,y,down,title='Overlay Host') {execFileSync('python',['-c',pointerSetup+`w=u.FindWindowW(None,${JSON.stringify(title)})\nassert w\np=wintypes.POINT(${Math.round(x)},${Math.round(y)})\nu.ClientToScreen(w,ctypes.byref(p))\nu.SetCursorPos(p.x,p.y)\ntime.sleep(0.04)\nu.SetCursorPos(p.x,p.y)\nu.mouse_event(${down?2:4},0,0,0,0)`],{windowsHide:true});}
for(const port of [43127,9222]) {const s=createServer();await new Promise((r,j)=>s.once('error',j).listen(port,'127.0.0.1',r));await new Promise(r=>s.close(r));}
const root=await mkdtemp(join(tmpdir(),'overlay-input-fix-'));
const child=spawn(resolve(process.argv[2]||'build/overlay_host.exe'),['--data-dir='+root],{env:{...process.env,OVERLAY_INPUT_TRACE:'1'},windowsHide:true,stdio:['ignore','pipe','pipe']});
let stderr='';child.stdout.resume();child.stderr.on('data',b=>stderr+=b);const exited=new Promise(r=>child.once('exit',r));const connections=[];
try {
 await eventually(()=>command('view-switcher.status'),'switcher registration');
 const ready=await eventually(async()=>{const s=await command('view-switcher.status');if(s.error)throw Error(s.error);return s.page&&!(await command('overlay.page.status',{page:s.page})).loading&&s;},'switcher document');
 const ui=await eventually(()=>connect('view_switcher/index.html'),'switcher CDP');connections.push(ui);
 await installPageFixture(command, root);
 const inventory=await command('overlay.runtime.inventory');
 const fixture=inventory.pages.find(p=>p.owner===fixtureId);assert(fixture);
 const fixtureView=inventory.views.find(v=>v.page===fixture.id&&!v.automatic);assert(fixtureView);
 await command('overlay.focus.set',{view:fixtureView.id});
 // The first physical key sequence must work, with no prior synthetic host input.
 for(const alt of [164,165]) {
  await inject([[alt,false]]);
  await delay(100);
  assert.equal((await command('view-switcher.status')).active,false,'Alt alone must not activate switcher');
  await inject([[83,false],[83,true]]);
  await eventually(async()=>{const v=(await command('overlay.runtime.inventory')).views.find(v=>v.id===ready.view);return v?.visible&&v.bound;},'Alt+S shows switcher');
  assert.equal((await command('overlay.focus.get')).view,fixtureView.id,'switcher must not take logical focus');
  assert.equal((await command('overlay.runtime.inventory')).views.find(v=>v.id===ready.view).interactive,false);
  await eventually(()=>ui.evaluate('document.querySelectorAll(".item").length>0'),'switcher items');
  await eventually(()=>ui.evaluate('[...document.querySelectorAll("canvas")].some(c=>c.width!==300)'), 'thumbnail readback');
  // Read the switcher's own compositor Surface. Populated DOM canvases alone
  // do not prove that Chromium submitted a frame to the desktop host.
  await eventually(async()=>{
   const scene=await command('overlay.scene.query'),surface=scene.views.find(v=>v.id===ready.view)?.surface;
   if(!scene.surfaces.find(s=>s.id===surface)?.generation)return false;
   const {request}=await command('overlay.view.frame.request',{view:ready.view,maxWidth:950,maxHeight:160});
   try {
    const frame=await eventually(async()=>{const f=await command('overlay.view.frame.poll',{request});return f.ready&&f;},'switcher Surface readback');
    const pixels=Buffer.from(frame.data,'base64'),colors=new Set();
    for(let i=0;i<pixels.length;i+=4)colors.add(pixels.readUInt32LE(i));
    return colors.size>100;
   }finally{await command('overlay.view.frame.cancel',{request}).catch(()=>{});}
  },'switcher compositor must contain cards and labels, not a solid background');
  await inject([[83,false],[83,true]]);
  await delay(80);
  const expected=await ui.evaluate('Number(document.querySelector(".selected")?.dataset.view)');assert(expected);
  await inject([[alt,true]]);
  await eventually(async()=>!(await command('overlay.runtime.inventory')).views.find(v=>v.id===ready.view).visible,'Alt up hides')
    .catch(async error=>{console.log(JSON.stringify({alt,switcher:await command('view-switcher.status'),input:await command('overlay.input.status'),focus:await command('overlay.focus.get')}));throw error;});
  assert.equal((await command('overlay.focus.get')).view,expected);
  await command('overlay.focus.set',{view:fixtureView.id});
 }
 console.log('PASS left/right Alt+S first press, topmost nonfocus switcher, thumbnail, S and Alt release commit');
 await command('overlay.view.update',{view:fixtureView.id,visible:false});
 await command('overlay.focus.clear');
 await inject([[164,false],[83,false],[83,true]]);
 await eventually(()=>ui.evaluate('document.querySelectorAll(".item").length>0'),'hidden View inventory');
 for(let i=0;i<30;i++) {
  if(await ui.evaluate(`Number(document.querySelector('.selected')?.dataset.view)===${fixtureView.id}`)) break;
  await inject([[83,false],[83,true]]); await delay(30);
 }
 assert(await ui.evaluate(`Number(document.querySelector('.selected')?.dataset.view)===${fixtureView.id}`));
 await inject([[164,true]]);
 await eventually(async()=> (await command('overlay.focus.get'))?.view===fixtureView.id,'commit opens hidden View');
 assert((await command('overlay.runtime.inventory')).views.find(v=>v.id===fixtureView.id).visible);
 console.log('PASS global Alt+S from outside focus reopens and focuses a hidden View');
 // Low render cap must not delay the command/input pump.
 await command('overlay.settings.update',{maxFrameRate:1});
 const began=Date.now();for(let i=0;i<8;i++)await command('overlay.focus.get');
 assert(Date.now()-began<700,'control requests must be independent of 1 FPS');
 await command('overlay.settings.update',{maxFrameRate:60});
 for(let i=0;i<24;i++){const r=await command('overlay.view.frame.request',{view:fixtureView.id,maxWidth:80,maxHeight:40});await command('overlay.view.frame.cancel',{request:r.request});}
 const r=await command('overlay.view.frame.request',{view:fixtureView.id,maxWidth:80,maxHeight:40});
 const frame=await eventually(async()=>{const f=await command('overlay.view.frame.poll',{request:r.request});return f.ready&&f;},'static readback after cancellations');assert(frame.width<=80&&frame.height<=40);
 for(let i=0;i<16;i++)await command('overlay.view.frame.request',{view:fixtureView.id,maxWidth:80,maxHeight:40});
 await delay(5200); // Also expire completed requests that were never polled.
 const afterExpiry=await command('overlay.view.frame.request',{view:fixtureView.id,maxWidth:80,maxHeight:40});
 await eventually(async()=> (await command('overlay.view.frame.poll',{request:afterExpiry.request})).ready,'abandoned readbacks reclaimed');
 console.log('PASS low-FPS command responsiveness, cancellation and abandoned-readback expiry');
 // This fixture tests a desktop View's own popup stacking. Keep the native
 // manager window from overlapping its click point or taking native focus.
 for(const window of await command('overlay.window.list'))await command('overlay.window.hide',{window:window.window});
 const fixtureUi=await connect(fixtureUrl);connections.push(fixtureUi);
 await fixtureUi.evaluate(`window.mouseTrace=[];for(const type of ['pointerdown','pointerup','click'])document.addEventListener(type,e=>window.mouseTrace.push({type,x:e.clientX,y:e.clientY,target:e.target.tagName}),true)`);
 // Place the parent at a higher order than the old popup constant to reproduce occlusion.
 await command('overlay.view.update',{view:fixtureView.id,topmost:true});
 let scene=await command('overlay.scene.query');const n=scene.nodes.find(n=>n.id===fixtureView.node);
 await command('overlay.scene.node.update',{id:n.id,matrix:n.matrix,order:20000});
 const desktop=scene.outputs.find(o=>o.kind==='desktop.overlay');
 const rect=await fixtureUi.evaluate('(()=>{const s=document.querySelector("select");s.selectedIndex=0;const r=s.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2,w:innerWidth,h:innerHeight}})()');
 const sx=desktop.width/2+n.matrix[12]-n.matrix[0]/2+rect.x*n.matrix[0]/rect.w;
 const sy=desktop.height/2-n.matrix[13]-n.matrix[5]/2+rect.y*n.matrix[5]/rect.h;
 for(let i=0;i<3;i++) {
  mouse(sx,sy,true);mouse(sx,sy,false);
  const popup=await eventually(async()=>{const s=await command('overlay.scene.query');const v=s.views.find(v=>v.visible&&s.surfaces.some(f=>f.id===v.surface&&f.source==='cef.popup'&&f.generation>0));return v&&{v,node:s.nodes.find(n=>n.id===v.node)};},'popup painted').catch(async error=>{
   console.error('Menu diagnostics',JSON.stringify({iteration:i,sx,sy,rect,node:n,focus:await command('overlay.focus.get'),pick:await command('overlay.scene.pick',{camera:desktop.camera,x:sx,y:sy,width:desktop.width,height:desktop.height,output:desktop.id}),events:await fixtureUi.evaluate('window.mouseTrace'),document:await fixtureUi.evaluate('({visibility:document.visibilityState,active:document.activeElement?.outerHTML,focused:document.hasFocus()})'),popups:(await command('overlay.scene.query')).surfaces.filter(s=>s.source==='cef.popup')}));throw error;
  });
  const p=popup.node.matrix;
  const px=desktop.width/2+n.matrix[12]+p[12]*n.matrix[0];
  const py=desktop.height/2-n.matrix[13]-p[13]*n.matrix[5];
  const hit=await command('overlay.scene.pick',{camera:desktop.camera,x:px,y:py,width:desktop.width,height:desktop.height,output:desktop.id});
  assert.equal(hit.view,popup.v.id,'popup must win picking above a topmost parent with order 20000');
  mouse(px,py,true);await delay(80);
  const menuFocus=await command('overlay.focus.get');
  if(menuFocus?.view!==fixtureView.id)console.error('Menu focus diagnostics',JSON.stringify({i,menuFocus,popup,px,py,scene:await command('overlay.scene.query'),events:await fixtureUi.evaluate('window.mouseTrace')}));
  assert.equal(menuFocus?.view,fixtureView.id,'menu mousedown must retain parent focus');
  mouse(px,py,false);
  await eventually(()=>fixtureUi.evaluate('document.querySelector("select").selectedIndex===1'),'menu selection');
  await fixtureUi.evaluate('document.querySelector("select").selectedIndex=0');
 }
 console.log('PASS real mouse/Raw Input popup selection, parent focus retention, high-order topmost parent');
 // Synthetic about:blank native popup probe is opt-in; normal manager menus
 // use a distinct Page setup. Do not treat its missing texture as a manager regression.
 if(process.env.OVERLAY_TEST_SYNTHETIC_NATIVE_POPUP) {
 // The same menu path in an independent native Output, over passthrough DOM.
 const native=await command('overlay.window.create',{title:'Popup Regression',x:80,y:80,width:420,height:260});
 await command('overlay.settings.update',{excludeFromCapture:false});
 const nativePage=await command('overlay.page.create',{url:'about:blank#native-menu-test',width:420,height:260});
 await command('overlay.page.attach',{page:nativePage.page,output:native.output,x:0,y:0,width:420,height:260});
 const nativeUi=await eventually(()=>connect('#native-menu-test'),'native menu document');connections.push(nativeUi);
 await nativeUi.evaluate(`document.body.innerHTML='<div data-ovl-input="passthrough" style="position:fixed;inset:0;background:#701010"><select data-ovl-input="capture" style="position:absolute;left:40px;top:40px;width:140px;background:#00ff00"><option>One</option><option>Two</option><option>Three</option></select></div>'`);
 const nativeScene=await command('overlay.scene.query');
 const nativeNode=nativeScene.nodes.find(n=>n.id===nativePage.node);
 await command('overlay.scene.node.update',{id:nativePage.node,matrix:nativeNode.matrix,order:20000});
 await command('overlay.scene.view.update',{id:nativePage.view,topmost:true});
 const nativeRect=await nativeUi.evaluate('(()=>{const r=document.querySelector("select").getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()');
 await command('overlay.window.show',{window:native.window});
 await delay(150);
 mouse(nativeRect.x,nativeRect.y,true,'Popup Regression');mouse(nativeRect.x,nativeRect.y,false,'Popup Regression');
 const nativePopup=await eventually(async()=>{const s=await command('overlay.scene.query');const v=s.views.find(v=>v.output===native.output&&v.visible&&v.overlayParent===nativePage.view);return v&&{view:v,node:s.nodes.find(n=>n.id===v.node)};},'native popup shown');
 const nx=210+nativePopup.node.matrix[12]*420, ny=130-nativePopup.node.matrix[13]*260;
 mouse(nx,ny,true,'Popup Regression');await delay(80);
 assert.equal((await command('overlay.focus.get')).view,nativePage.view);
 mouse(nx,ny,false,'Popup Regression');
 await eventually(()=>nativeUi.evaluate('document.querySelector("select").selectedIndex===1'),'native menu selects over passthrough DOM');
 await command('overlay.window.close',{window:native.window});
 console.log('PASS native menu selection over passthrough DOM retains owner focus');
 }
 execFileSync(process.execPath,[resolve('tests/host_hotkey_e2e.mjs')],{stdio:'inherit',timeout:30000});
 await command('overlay.script.stop',{id:'view-switcher'});
 assert(!(await command('overlay.hotkey.list')).bindings.some(b=>b.id.startsWith('view-switcher.')));
 assert(!(await command('overlay.runtime.inventory')).pages.some(p=>p.owner==='view-switcher'));
 console.log('PASS plugin stop removes commands, bindings and pages');
 assert(!stderr.includes('CEF surface import failed'),stderr);
} finally {
 await inject([[83,true],[9,true],[164,true],[165,true]]);
 execFileSync('python',['-c',pointerSetup+`u.mouse_event(4,0,0,0,0)\nu.SetCursorPos(${pointer[0]},${pointer[1]})`]);
 for(const c of connections)c.close();
 await writeFile(join(root,'host.stderr.log'),stderr);
 try{await command('overlay.shutdown');}catch{}
 const timer=setTimeout(()=>child.kill(),5000);await exited;clearTimeout(timer);
 console.log('Profile:',root);
}
