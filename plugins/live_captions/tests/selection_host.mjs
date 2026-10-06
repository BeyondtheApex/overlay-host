// Installed CEF + physical Win32 drag. Forces unchanged row revisions only;
// never changes the native transcript, configuration, capture or clipboard.
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {writeFile,mkdir} from 'node:fs/promises';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../../mcp_gateway/host-client.mjs';
import {geometry,corners} from '../../view_editor/geometry.mjs';
const host=new HostClient(43127,10000);await host.connect();
async function command(name,args={}){const r=await host.request(name,args);if(r.code)throw Error(r.error);return JSON.parse(r.result||'null');}
const inventory=await command('overlay.runtime.inventory'),focus=await command('overlay.focus.get');
const view=inventory.views.find(v=>v.owner==='live-captions'&&!v.overlayParent&&inventory.pages.find(p=>p.id===v.page)?.url.endsWith('/captions.html'));assert(view);
const target=(await(await fetch('http://127.0.0.1:9222/json')).json()).find(t=>t.url==='ovl-plugin://live-captions/web/captions.html'),socket=new WebSocket(target.webSocketDebuggerUrl);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});let id=0;const pending=new Map();
socket.onmessage=e=>{const m=JSON.parse(e.data);pending.get(m.id)?.(m);pending.delete(m.id);};
async function evaluate(expression){const key=++id;const reply=new Promise((r,j)=>{const timer=setTimeout(()=>{pending.delete(key);j(Error('CDP timeout'));},8000);pending.set(key,m=>{clearTimeout(timer);m.error?j(Error(JSON.stringify(m.error))):r(m.result);});});socket.send(JSON.stringify({id:key,method:'Runtime.evaluate',params:{expression,returnByValue:true,awaitPromise:true}}));const result=await reply;if(result.exceptionDetails)throw Error(JSON.stringify(result.exceptionDetails));return result.result.value;}
const python=process.env.PYTHON||'C:/ProgramData/miniconda3/python.exe';
const setup=`import ctypes,time\nfrom ctypes import wintypes\nu=ctypes.windll.user32\nu.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))\nu.FindWindowW.argtypes=[ctypes.c_wchar_p,ctypes.c_wchar_p]\nu.FindWindowW.restype=ctypes.c_void_p\nu.ClientToScreen.argtypes=[ctypes.c_void_p,ctypes.POINTER(wintypes.POINT)]\n`;
const run=code=>execFileSync(python,['-c',setup+code],{encoding:'utf8',windowsHide:true});
const pointer=JSON.parse(run('p=wintypes.POINT()\nu.GetCursorPos(ctypes.byref(p))\nprint([p.x,p.y])'));
let instrumented=false,original;
try{
 assert(!await evaluate("!!document.querySelector('dialog[open]')||!getSelection().isCollapsed"),'close dialogs and release existing selection before testing');
 await command('captions.show');await delay(350);
 for(let n=0;n<40&&!await evaluate("!!document.querySelector('.words')");n++)await delay(100);
 assert(await evaluate("!!document.querySelector('.words')"),'existing transcript required');
 original=await evaluate("({scroll:document.getElementById('transcript').scrollTop,follow:document.getElementById('follow').hidden})");
 await evaluate(`import('./virtual.mjs').then(({VirtualTranscript})=>{const original=VirtualTranscript.prototype.paint;window.__selectionHost={original,prototype:VirtualTranscript.prototype};VirtualTranscript.prototype.paint=function(){window.__selectionHost.list=this;VirtualTranscript.prototype.paint=original;return original.call(this);};document.getElementById('transcript').dispatchEvent(new Event('scroll'));})`);instrumented=true;await delay(100);
 assert(await evaluate("!!window.__selectionHost.list"),'live virtual list captured');
 const point=await evaluate(`(()=>{const pane=document.getElementById('transcript'),bounds=pane.getBoundingClientRect(),words=[...pane.querySelectorAll('.words')].find(e=>{const r=e.getBoundingClientRect();return r.top>=bounds.top&&r.bottom<bounds.bottom&&e.firstChild?.length>=4;});if(!words)return null;const node=words.firstChild,range=document.createRange();range.setStart(node,0);range.setEnd(node,Math.min(node.length,8));const r=range.getClientRects()[0];Object.assign(window.__selectionHost,{node,text:node.data});return {start:[(r.x+1)/innerWidth,(r.y+r.height/2)/innerHeight],end:[(r.right-1)/innerWidth,(r.y+r.height/2)/innerHeight]};})()`);assert(point,'visible selectable text required');
 const p=corners(geometry(await command('overlay.scene.query'),view.id));
 const xy=uv=>[p[0][0]+uv[0]*(p[1][0]-p[0][0])+uv[1]*(p[3][0]-p[0][0]),p[0][1]+uv[0]*(p[1][1]-p[0][1])+uv[1]*(p[3][1]-p[0][1])];
 const [sx,sy]=xy(point.start),[ex,ey]=xy(point.end);
 run(`w=u.FindWindowW(None,'Overlay Host')\nassert w\np=wintypes.POINT(${Math.round(sx)},${Math.round(sy)})\nu.ClientToScreen(w,ctypes.byref(p))\nu.SetCursorPos(p.x,p.y)\ntime.sleep(.1)\nu.mouse_event(2,0,0,0,0)`);await delay(100);
 await evaluate("__selectionHost.list.setRows(__selectionHost.list.latestRows,true)");await delay(100);assert(await evaluate("__selectionHost.node.isConnected&&__selectionHost.node.data===__selectionHost.text"),'mouse-down protects the row before range creation');
 run(`w=u.FindWindowW(None,'Overlay Host')\nfor i in range(1,6):\n p=wintypes.POINT(round(${sx}+(${ex}-${sx})*i/5),round(${sy}+(${ey}-${sy})*i/5))\n u.ClientToScreen(w,ctypes.byref(p))\n u.SetCursorPos(p.x,p.y)\n time.sleep(.03)\nu.mouse_event(4,0,0,0,0)`);await delay(150);
 assert(await evaluate("__selectionHost.selected=getSelection().toString();__selectionHost.selected.length>0&&__selectionHost.list.holding"),'Win32 drag creates protected selection');
 for(let i=0;i<3;i++){await evaluate("__selectionHost.list.setRows(__selectionHost.list.latestRows,true)");await delay(100);}
 assert(await evaluate("getSelection().toString()===__selectionHost.selected&&__selectionHost.node.isConnected&&__selectionHost.list.selectedText()===__selectionHost.selected&&document.getElementById('copy').textContent==='复制选区'"),'forced live revisions retain exact selected text');
 await evaluate("getSelection().removeAllRanges()");await delay(150);
 assert(await evaluate("!__selectionHost.list.holding&&!__selectionHost.node.isConnected&&document.getElementById('copy').textContent==='复制'"),'release applies pending row rendering');
 const regions=await command('overlay.page.input.regions',{page:view.page});assert.equal(regions.regions.length,1);
 const out=resolve(import.meta.dirname,'../results/selection');await mkdir(out,{recursive:true});await writeFile(resolve(out,'HOST-PASS.json'),JSON.stringify({passed:true,checks:['physical Win32 drag on installed caption text','initial pointer-down locks the row','three forced row rerenders preserve selection and DOM text node','selection is available for exact copy','release applies pending render','one Overlay input region'],nativeTranscriptModified:false,clipboardModified:false},null,2));console.log('PASS installed CEF selection with physical Win32 drag and row revisions');
}finally{
 try{run(`u.mouse_event(4,0,0,0,0)\nu.SetCursorPos(${pointer[0]},${pointer[1]})`);if(instrumented)await evaluate(`getSelection().removeAllRanges();if(window.__selectionHost){__selectionHost.prototype.paint=__selectionHost.original;if(__selectionHost.list){__selectionHost.list.follow=${!!original?.follow};__selectionHost.list.schedule();}delete window.__selectionHost;}document.getElementById('transcript').scrollTop=${original?.scroll||0};`);if(!view.visible)await command('captions.hide');if(focus?.view)await command('overlay.focus.set',{view:focus.view});}finally{socket.close();host.close();}
}
