// Real Win32 pointer + CEF editor regression. Uses an isolated data root.
// node tests/view_editor_runtime_test.mjs build/overlay_host.exe
// Set OVERLAY_TEST_PHYSICAL_SHORTCUT=1 to open using real Ctrl+Shift+R.
import assert from 'node:assert/strict';
import {installPageFixture, fixtureId} from './runtime_page_fixture.mjs';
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
 return {close:()=>socket.close(),call,evaluate:async expression=>{const v=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(v.exceptionDetails)throw Error(JSON.stringify(v.exceptionDetails));return v.result.value;}};
}
const pointerSetup = `import ctypes,time\nfrom ctypes import wintypes\nu=ctypes.windll.user32\nu.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))\nu.FindWindowW.argtypes=[ctypes.c_wchar_p,ctypes.c_wchar_p]\nu.FindWindowW.restype=ctypes.c_void_p\nu.ClientToScreen.argtypes=[ctypes.c_void_p,ctypes.POINTER(wintypes.POINT)]\n`;
const pointer = JSON.parse(execFileSync('python',['-c',pointerSetup+`p=wintypes.POINT()\nu.GetCursorPos(ctypes.byref(p))\nprint([p.x,p.y])`],{encoding:'utf8'}));
// Let the host process the move and its DOM passthrough policy before pressing.
function mouse(x,y,down,title='Overlay Host') {execFileSync('python',['-c',pointerSetup+`w=u.FindWindowW(None,${JSON.stringify(title)})\nassert w\np=wintypes.POINT(${Math.round(x)},${Math.round(y)})\nu.ClientToScreen(w,ctypes.byref(p))\nu.SetCursorPos(p.x,p.y)\ntime.sleep(0.04)\nu.SetCursorPos(p.x,p.y)\nu.mouse_event(${down?2:4},0,0,0,0)`],{windowsHide:true});}
function moveMouse(x,y) {execFileSync('python',['-c',pointerSetup+`w=u.FindWindowW(None,'Overlay Host')\nassert w\np=wintypes.POINT(${Math.round(x)},${Math.round(y)})\nu.ClientToScreen(w,ctypes.byref(p))\nu.SetCursorPos(p.x,p.y)\ntime.sleep(0.04)`],{windowsHide:true});}
for(const port of [43127,9222]) {const s=createServer();await new Promise((r,j)=>s.once('error',j).listen(port,'127.0.0.1',r));await new Promise(r=>s.close(r));}
const root=await mkdtemp(join(tmpdir(),'overlay-input-fix-'));
const child=spawn(resolve(process.argv[2]||'build/overlay_host.exe'),['--data-dir='+root],{env:{...process.env,OVERLAY_INPUT_TRACE:'1'},windowsHide:true,stdio:['ignore','pipe','pipe']});
let stderr='';child.stdout.resume();child.stderr.on('data',b=>stderr+=b);const exited=new Promise(r=>child.once('exit',r));const connections=[];
try {
 await eventually(()=>command('view-editor.status'),'editor registration');
 await installPageFixture(command, root);
 const inventory=await command('overlay.runtime.inventory');
 const fixture=inventory.pages.find(p=>p.owner===fixtureId);
 const target=inventory.views.find(v=>v.page===fixture.id&&!v.automatic);
 await eventually(async()=> (await command('overlay.hotkey.list')).bindings.some(b=>b.id==='view-editor.open'&&b.effective),'editor default ready');
 await command('overlay.input.shared.set',false);
 await command('overlay.focus.set',{view:target.id});
 await delay(100);
 if(process.env.OVERLAY_TEST_PHYSICAL_SHORTCUT)await inject([[162,false],[160,false],[82,false],[82,true],[160,true],[162,true]]);
 else await command('view-editor.open',{view:target.id});
 const editor=await eventually(async()=>{const s=await command('view-editor.status');if(s.error)throw Error(s.error);return s.page&&s;},'editor opens').catch(async error=>{console.log(JSON.stringify({status:await command('view-editor.status'),focus:await command('overlay.focus.get'),input:await command('overlay.input.status'),hotkeys:await command('overlay.hotkey.list')}));throw error;});
 const ui=await eventually(()=>connect('ovl-plugin://view-editor/index.html'),'editor CDP');connections.push(ui);
 await eventually(()=>ui.evaluate('document.querySelector("#mask").getAttribute("points")'),'editor mask');
 assert.equal((await command('overlay.focus.get')).view,target.id);
 await command('overlay.view.transform',{view:target.id,position:[-200,100,100],rotation:[0,0,0],scale:[600,350,1]});
 await delay(600);
 const beforeMouse=(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix;
 const realHandle=await ui.evaluate(`(()=>{const r=document.querySelector('#move').getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
 mouse(realHandle.x,realHandle.y,true);
 mouse(realHandle.x+18,realHandle.y+12,false);
 await eventually(async()=>Math.abs((await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix[12]-beforeMouse[12]-18)<2,'Win32 editor drag');
 assert.equal((await command('overlay.focus.get')).view,target.id,'auxiliary controls retain target focus');
 console.log('PASS real Win32 mouse capture and auxiliary focus retention');
 await delay(600);
 const image=await ui.call('Page.captureScreenshot',{format:'png'});
 await writeFile(join(root,'view-editor.png'),Buffer.from(image.data,'base64'));
 const initial=(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix;
 // Exercise DOM pointer capture and the actual scene commit boundary.
 await ui.evaluate(`window.commits=0;const original=overlay.host.call;overlay.host.call=(name,args)=>{if(name==='view-editor.apply'&&args.matrix)window.commits++;return original(name,args)};`);
 const start=await ui.evaluate(`(()=>{const r=document.querySelector('#move').getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
 await ui.call('Input.dispatchMouseEvent',{type:'mouseMoved',...start});
 await ui.call('Input.dispatchMouseEvent',{type:'mousePressed',...start,button:'left',buttons:1,clickCount:1});
 for(let i=1;i<=5;i++)await ui.call('Input.dispatchMouseEvent',{type:'mouseMoved',x:start.x+i*8,y:start.y+i*5,button:'left',buttons:1});
 assert.deepEqual((await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix,initial,'preview must not mutate target');
 assert.equal(await ui.evaluate('window.commits'),0);
 const preview=await ui.evaluate('document.querySelector("#mask").getAttribute("points")');assert(preview);
 await ui.call('Input.dispatchMouseEvent',{type:'mouseReleased',x:start.x+40,y:start.y+25,button:'left',buttons:0,clickCount:1});
 await eventually(async()=>await ui.evaluate('window.commits===1')&&(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix[12]!==initial[12],'single move commit').catch(async e=>{console.log(JSON.stringify({status:await command('view-editor.status'),ui:await ui.evaluate('({commits:window.commits,error:document.querySelector("#error").textContent})')}));throw e;});
 const moved=(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix;
 assert(Math.abs(moved[12]-initial[12]-40)<1);assert(Math.abs(moved[13]-initial[13]+25)<1);
 assert.equal((await command('view-editor.status')).target,target.id,'editor remains open');
 await delay(550);
 const corner=await ui.evaluate(`(()=>{const r=document.querySelector('[data-handle="se"]').getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
 await ui.call('Input.dispatchMouseEvent',{type:'mouseMoved',...corner});
 await ui.call('Input.dispatchMouseEvent',{type:'mousePressed',...corner,button:'left',buttons:1,clickCount:1});
 await ui.call('Input.dispatchMouseEvent',{type:'mouseMoved',x:corner.x+50,y:corner.y+30,button:'left',buttons:1});
 assert.deepEqual((await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix,moved);
 await ui.call('Input.dispatchMouseEvent',{type:'mouseReleased',x:corner.x+50,y:corner.y+30,button:'left',buttons:0,clickCount:1});
 await eventually(async()=> (await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix[0]>moved[0]+49,'resize commit');
 assert.equal(await ui.evaluate('window.commits'),2);
 const applied=await ui.evaluate(`overlay.host.call('view-editor.apply',{view:${target.id},opacity:.55,zoomLevel:2})`);
 assert(Math.abs(applied.opacity-.55)<1e-5);assert.equal(applied.zoomLevel,2);
 assert.equal((await command('overlay.page.status',{page:fixture.id})).zoomLevel,2);
 assert.equal((await command('view-editor.status')).target,target.id);
 // A fully transparent target must leave its editing controls usable.
 await ui.evaluate(`overlay.host.call('view-editor.apply',{view:${target.id},opacity:0})`);
 assert.equal((await command('view-editor.status')).target,target.id);
 await ui.evaluate(`overlay.host.call('view-editor.apply',{view:${target.id},opacity:.55})`);
 console.log('PASS actual page drag/resize commit, zero opacity recovery and zoom controls');
 // General API carries all six axes; the 2D UI preserves them.
 await command('overlay.view.transform',{view:target.id,position:[20,30,140],rotation:[.15,.2,.1],scale:[600,350,1]});
 const threeD=await command('view-editor.snapshot');
 assert.equal(threeD.geometry.matrix[14],140);assert.notEqual(threeD.geometry.matrix[2],0);assert.notEqual(threeD.geometry.matrix[6],0);
 await assert.rejects(command('view-editor.apply',{view:target.id,expected:initial,matrix:moved}),/changed|改变/);
 await ui.evaluate(`void overlay.host.call('view-editor.close'); true`);
 await eventually(async()=>!(await command('view-editor.status')).page,'explicit close');
 assert(!(await command('overlay.runtime.inventory')).pages.some(p=>p.owner==='view-editor'));
 // Ctrl hold selects the actual hovered View without requiring focus.
 // Keep the native manager window from occluding this desktop fixture.
 for(const window of await command('overlay.window.list'))await command('overlay.window.hide',{window:window.window});
 await command('overlay.view.transform',{view:target.id,position:[-200,100,100],rotation:[0,0,0],scale:[600,350,1]});
 const out=(await command('overlay.scene.query')).outputs.find(o=>o.id===target.output);
 const hover={x:out.width/2-200,y:out.height/2-100};
 mouse(hover.x,hover.y,false);
 await eventually(async()=>(await command('overlay.hotkey.list')).bindings.some(b=>b.id==='view-editor.quick'&&b.effective),'Ctrl default ready');
 await inject([[162,false]]);
 await eventually(async()=>{const s=await command('view-editor.status');return s.active&&s.target===target.id;},'physical Ctrl hover');
 const quickUi=await eventually(()=>connect('ovl-plugin://view-editor/index.html'),'quick editor CDP');connections.push(quickUi);
 await eventually(()=>quickUi.evaluate('document.querySelector("#mask").getAttribute("points")'),'quick mask');
 assert.equal(await quickUi.evaluate('document.querySelector("#toolbar").hidden'),true);
 await quickUi.evaluate(`window.commits=0;const original=overlay.host.call;overlay.host.call=(name,args)=>{if(name==='view-editor.apply'&&args.matrix)window.commits++;return original(name,args)};`);
 const quickBefore=(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix;
 const maskBefore=await quickUi.evaluate('document.querySelector("#mask").getAttribute("points")');
 // Quick mode observes the real OS pointer/button state. Mixing it with CDP's
 // separate synthetic mouse can cancel pointer capture during an OS move.
 mouse(hover.x,hover.y,true);
 await eventually(async()=>(await command('view-editor.status')).dragging,'quick drag locked');
 moveMouse(hover.x+35,hover.y+22);
 assert.notEqual(await quickUi.evaluate('document.querySelector("#mask").getAttribute("points")'),maskBefore);
 assert.deepEqual((await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix,quickBefore);
 assert.equal(await quickUi.evaluate('window.commits'),0);
 mouse(hover.x+35,hover.y+22,false);
 await eventually(async()=>Math.abs((await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix[12]-quickBefore[12]-35)<1,'quick single commit').catch(async e=>{console.log(JSON.stringify({status:await command('view-editor.status'),before:quickBefore,after:(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix,ui:await quickUi.evaluate('({commits:window.commits,error:document.querySelector("#error").textContent})')}));throw e;});
 assert.equal(await quickUi.evaluate('window.commits'),1);
 await eventually(async()=>!(await command('view-editor.status')).dragging,'move unlock');
 const quickMoved=(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix;
 const quickCorner=await quickUi.evaluate(`(()=>{const r=document.querySelector('[data-handle="se"]').getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
 mouse(quickCorner.x,quickCorner.y,true);
 await eventually(async()=>(await command('view-editor.status')).dragging,'quick resize locked');
 moveMouse(quickCorner.x+42,quickCorner.y+24);
 assert.deepEqual((await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix,quickMoved);
 mouse(quickCorner.x+42,quickCorner.y+24,false);
 await eventually(async()=>(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix[0]>quickMoved[0]+41,'quick resize commit');
 assert.equal(await quickUi.evaluate('window.commits'),2);
 await eventually(async()=>!(await command('view-editor.status')).dragging,'resize unlock');
 // Releasing Ctrl in the middle of a drag cancels its uncommitted preview.
 const cancelBefore=(await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix;
 mouse(hover.x,hover.y,true);
 moveMouse(hover.x+90,hover.y+60);
 await inject([[162,true]]);
 mouse(hover.x+90,hover.y+60,false);
 await eventually(async()=>{const s=await command('view-editor.status');return !s.active&&!s.page;},'physical Ctrl release');
 assert.deepEqual((await command('overlay.scene.query')).nodes.find(n=>n.id===target.node).matrix,cancelBefore);
 console.log('PASS physical Ctrl hold/release, mask-body drag/resize, live preview, one commit and cancellation');
 const manager=await connect('ovl-plugin://workspace-manager/index.html');connections.push(manager);
 const engine=await manager.evaluate("overlay.host.call('fyde_rhythm.engine.status')");
 assert.equal(engine.loaded,true);assert.equal(typeof (await manager.evaluate("overlay.host.call('fyde_rhythm.mode.get')")),'boolean');
 assert(!(await command('overlay.commands.list')).some(c=>['overlay.ime.toggle','overlay.ime.schema.cycle','overlay.ime.action'].includes(c.name)));
 console.log('PASS native plugin action via manager and generic owned Page request/reply');
 const native=await command('overlay.window.create',{title:'View Editor Regression',x:80,y:80,width:640,height:480});
 const nativePage=await command('overlay.page.create',{url:'about:blank#native-editor-target',width:300,height:200});
 await command('overlay.page.attach',{page:nativePage.page,output:native.output,x:100,y:100,width:300,height:200});
 await command('view-editor.open',{view:nativePage.view});
 await eventually(async()=> (await command('view-editor.status')).target===nativePage.view,'native output editor opens');
 const nativeSnapshot=await command('view-editor.snapshot');
 await command('view-editor.apply',{view:nativePage.view,opacity:.4});
 assert.equal((await command('overlay.scene.query')).views.find(v=>v.id===nativePage.view).output,native.output);
 assert.equal(nativeSnapshot.geometry.output.id,native.output);
 await command('view-editor.close');
 await command('overlay.window.show',{window:native.window});
 mouse(220,180,false,'View Editor Regression');
 await inject([[163,false]]);
 await eventually(async()=>{mouse(220,180,false,'View Editor Regression');const s=await command('view-editor.status');return s.active&&s.target===nativePage.view;},'right Ctrl native hover').catch(async e=>{console.log(JSON.stringify({status:await command('view-editor.status'),pointer:await command('overlay.input.pointer'),nativePage}));throw e;});
 const nativeQuickPage=(await command('view-editor.status')).page;
 mouse(hover.x,hover.y,false);
 await eventually(async()=>(await command('view-editor.status')).target===target.id,'hover switches to desktop');
 assert.equal((await command('view-editor.status')).page,nativeQuickPage,'reuse Page across Outputs');
 mouse(220,180,false,'View Editor Regression');
 await eventually(async()=>(await command('view-editor.status')).target===nativePage.view,'hover switches back to native');
 await inject([[163,true]]);
 await eventually(async()=>!(await command('view-editor.status')).page,'right Ctrl release');
 await command('view-editor.open',{view:nativePage.view});
 await eventually(async()=>(await command('view-editor.status')).target===nativePage.view,'reopen native editor');
 await command('overlay.window.close',{window:native.window});
 // Closing a native Output already destroys its attached Pages, including the editor.
 await eventually(async()=>!(await command('view-editor.status')).page,'native window editor cleanup');
 assert(!(await command('overlay.runtime.inventory')).pages.some(p=>p.id===nativePage.page));
 console.log('PASS native Output placement and opacity preserve output');
 await command('overlay.script.stop',{id:'view-editor'});
 assert(!(await command('overlay.hotkey.list')).bindings.some(b=>b.id==='view-editor.open'));
 console.log('PASS editor command/default, bridge, live preview, single move/resize commits, persistent mask, opacity, zoom, 6DOF, stale edit rejection and cleanup');
} finally {
 await inject([[9,true],[162,true],[163,true],[164,true],[165,true]]);
 execFileSync('python',['-c',pointerSetup+`u.mouse_event(4,0,0,0,0)\nu.SetCursorPos(${pointer[0]},${pointer[1]})`]);
 for(const c of connections)c.close();
 await writeFile(join(root,'host.stderr.log'),stderr);
 try{await command('overlay.shutdown');}catch{}
 const timer=setTimeout(()=>child.kill(),5000);await exited;clearTimeout(timer);
 console.log('Profile:',root);
}

