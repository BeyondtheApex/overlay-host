// Real CEF + Win32 regression, with an isolated profile and guaranteed cleanup.
// node tests/markdown_container_runtime_test.mjs build/overlay_host.exe
import assert from 'node:assert/strict';
import {spawn, execFileSync} from 'node:child_process';
import {createConnection, createServer as netServer} from 'node:net';
import {createServer} from 'node:http';
import {mkdtemp, writeFile, rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve, dirname} from 'node:path';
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
let lastClick;
async function physicalClick(ui,view,selector) {
 const uv=await ui.evaluate(`(()=>{const r=document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect();return [(r.x+r.width/2)/innerWidth,(r.y+r.height/2)/innerHeight]})()`);
 const g=geometry(await command('overlay.scene.query'),view);
 const p=corners(g),x=p[0][0]+uv[0]*(p[1][0]-p[0][0])+uv[1]*(p[3][0]-p[0][0]),
  y=p[0][1]+uv[0]*(p[1][1]-p[0][1])+uv[1]*(p[3][1]-p[0][1]);
 lastClick={view,selector,uv,x,y};
 execFileSync('python',['-c',pointerSetup+`w=u.FindWindowW(None,'Overlay Host')\nassert w\np=wintypes.POINT(${Math.round(x)},${Math.round(y)})\nu.ClientToScreen(w,ctypes.byref(p))\nu.SetCursorPos(p.x,p.y)\ntime.sleep(.1)\nu.mouse_event(2,0,0,0,0)\ntime.sleep(.03)\nu.mouse_event(4,0,0,0,0)`],{windowsHide:true});
}
async function painted(view) {const s=await command('overlay.scene.query');const v=s.views.find(v=>v.id===view);return v?.visible&&v.output&&s.surfaces.find(s=>s.id===v.surface)?.generation>0;}
for(const port of [43127,9222]) {const s=netServer();await new Promise((r,j)=>s.once('error',j).listen(port,'127.0.0.1',r));await new Promise(r=>s.close(r));}
const root=await mkdtemp(join(tmpdir(),'overlay-markdown-'));
const server=createServer((req,res)=>{res.setHeader('Content-Type','text/html');const first=req.url==='/first';res.end(`<!doctype html><style>body{background:${first?'#2468ac':'#ac6824'};color:white;font:22px sans-serif}button,input{font:22px sans-serif;padding:10px}a{display:block;margin:20px}</style><h1>Destination ${req.url}</h1><button id="count" onclick="this.textContent='Clicks '+(++window.navClicks)">Clicks 0</button><input id="entry"><a href="http://${first?'localhost':'127.0.0.1'}:${server.address().port}/${first?'second':'first'}">Next</a><script>window.navClicks=0;window.navCached=false;addEventListener('pageshow',e=>window.navCached=e.persisted);</script>`);});
await new Promise(r=>server.listen(0,'127.0.0.1',r));const destination=`http://127.0.0.1:${server.address().port}/first`;
const exe=resolve(process.argv[2]||'build/overlay_host.exe');
const imageFile=join(dirname(exe),'markdown_container','regression-image.svg');
await writeFile(imageFile,'<svg xmlns="http://www.w3.org/2000/svg" width="160" height="70"><rect width="160" height="70" fill="#3684c8"/></svg>');
const child=spawn(exe,['--data-dir='+root],{windowsHide:true,stdio:['ignore','pipe','pipe']});
let stderr='';child.stdout.resume();child.stderr.on('data',b=>stderr+=b);const exited=new Promise(r=>child.once('exit',r));const connections=[];
try {
 await eventually(()=>command('markdown-container.status'),'plugin registration');
 const markdown=`# Markdown acceptance\n\n[Local link](${destination})\n\n![Local image](regression-image.svg)\n\nInline $E=mc^2$\n\n$$\n\\int_0^1 x^2\\,dx=\\frac13\n$$\n\n\`\`\`mermaid\nflowchart LR\n A[Markdown] --> B[Rendering]\n\`\`\`\n\n| A | B |\n|---|---|\n| 1 | 2 |\n\n${'Selectable text and scrolling.\n\n'.repeat(50)}`;
 await command('markdown-container.show',{markdown,width:720,height:480});
 const state=await eventually(async()=>{const s=await command('markdown-container.status');if(s.error)throw Error(s.error);return s.toolbarView&&s;},'created');
 const ui=await eventually(()=>connect('markdown-container/index.html'),'content');connections.push(ui);
 const toolbar=await eventually(()=>connect('markdown-container/toolbar.html'),'toolbar');connections.push(toolbar);
 await eventually(()=>painted(state.view),'content frame');await eventually(()=>painted(state.toolbarView),'toolbar frame');
 await eventually(()=>ui.evaluate('document.querySelector(".mermaid svg") && document.querySelectorAll(".katex").length===2 && document.querySelector("img").naturalWidth>0'),'rich content');
 await eventually(()=>ui.evaluate('document.querySelector(".viewport").scrollTop>5'),'slow autoscroll');
 await physicalClick(ui,state.view,'h1');
 await eventually(async()=>!(await command('markdown-container.status')).autoScroll,'first interaction pause');
 let top=await ui.evaluate('document.querySelector(".viewport").scrollTop');await delay(300);assert.equal(await ui.evaluate('document.querySelector(".viewport").scrollTop'),top);
 await physicalClick(toolbar,state.toolbarView,'[data-action="resume"]');
 await eventually(()=>ui.evaluate('document.querySelector(".viewport").scrollTop>2'),'resume');
 assert.equal((await command('overlay.focus.get')).view,state.view,'toolbar must not steal focus');
 await command('markdown-container.autoscroll',false);
 await command('markdown-container.tab.create',{tabId:'other',title:'Other',markdown:'# Other tab',activate:false});
 await command('markdown-container.tab.update',{tabId:'other',markdown:'# Updated other tab'});
 await delay(150);assert.equal((await command('markdown-container.status')).activeTab,'main');
 await command('markdown-container.tab.select',{tabId:'other'});
 await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Updated other tab"'),'select updated tab');
 await command('markdown-container.tab.select',{tabId:'main'});
 await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Markdown acceptance"'),'return main tab');
 console.log('PASS rich rendering, initial slow scroll, interaction pause, toolbar resume, independent tab update');
 if(process.env.OVERLAY_TEST_NETWORK_IMAGE) {
  await command('markdown-container.tab.create',{tabId:'image',markdown:'![Remote](https://www.w3.org/Icons/w3c_home.png)',autoScroll:false});
  await eventually(()=>toolbar.evaluate('document.querySelector(".tabs .active .tab-select")?.textContent==="image"'),'image tab selected');
  await eventually(()=>ui.evaluate('document.querySelector("img")?.src.includes("www.w3.org") && document.querySelector("img").naturalWidth>0'),'HTTPS image',600)
   .catch(async e=>{console.log(await ui.evaluate('JSON.stringify({image:document.querySelector("img")?.outerHTML,complete:document.querySelector("img")?.complete,viewport:[innerWidth,innerHeight,document.visibilityState],bounds:document.querySelector("img")?.getBoundingClientRect(),resources:performance.getEntriesByType("resource").filter(e=>e.name.includes("w3c_home")).map(e=>({name:e.name,duration:e.duration,responseStatus:e.responseStatus}))})'));console.log(await ui.evaluate('Promise.race([fetch(document.querySelector("img").src).then(async r=>({status:r.status,headers:[...r.headers],size:(await r.arrayBuffer()).byteLength})).catch(e=>({error:String(e)})),new Promise(r=>setTimeout(()=>r("network timeout"),3000))])'));throw e;});
  // Reload the original URL after several host ticks.
  await delay(600);
  await ui.evaluate('document.querySelector("img").src += "?reload=1"');
  await eventually(()=>ui.evaluate('document.querySelector("img")?.complete && document.querySelector("img").naturalWidth>0'),'HTTPS image reload',600);
  await command('markdown-container.tab.close',{tabId:'image'});
  await command('markdown-container.tab.select',{tabId:'main'});
  await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Markdown acceptance"'),'return from network image');
  console.log('PASS remote HTTPS image and reload');
 }
 const initial=(await command('overlay.runtime.inventory')).views.find(v=>v.id===state.view).transform;
 const moved=[...initial];moved[0]=800;moved[5]=500;moved[12]=100;moved[13]=-60;
 await command('overlay.view.transform',{view:state.view,matrix:moved});await delay(200);
 const toolbarGeometry=geometry(await command('overlay.scene.query'),state.toolbarView);
 const toolbarCorners=corners(toolbarGeometry);
 assert(Math.abs(toolbarCorners[1][0]-toolbarCorners[0][0]-800)<.01);
 assert(Math.abs(toolbarCorners[3][1]-toolbarCorners[0][1]-52)<.01,'toolbar retains its height after parent resize');
 await eventually(()=>toolbar.evaluate('innerWidth===800 && innerHeight===52'),'toolbar viewport reflow');
 for(const [width,height,angle] of [[360,760,0],[1050,180,0],[600,400,.25]]) {
  await command('overlay.view.transform',{view:state.view,position:[0,0,100],rotation:[0,0,angle],scale:[width,height,1]});
  const g=geometry(await command('overlay.scene.query'),state.toolbarView),p=corners(g);
  assert(Math.abs(Math.hypot(p[1][0]-p[0][0],p[1][1]-p[0][1])-width)<.01,'toolbar tracks owner width');
  assert(Math.abs(Math.hypot(p[3][0]-p[0][0],p[3][1]-p[0][1])-52)<.01,'toolbar height independent of aspect ratio/rotation');
  await eventually(()=>toolbar.evaluate(`innerWidth===${width} && innerHeight===52`),'toolbar viewport size');
  await command('markdown-container.autoscroll',false);
  await physicalClick(toolbar,state.toolbarView,'[data-action="resume"]');
  await eventually(async()=>(await command('markdown-container.status')).autoScroll,'resized toolbar hit testing');
 }
 await command('overlay.view.transform',{view:state.view,position:[100,-50,100],scale:[800,500,1]});
 await eventually(()=>toolbar.evaluate('innerWidth===800 && innerHeight===52'),'restore toolbar viewport');
 await command('markdown-container.autoscroll',false);
 assert(Math.abs((toolbarCorners[1][0]+toolbarCorners[0][0])/2-toolbarGeometry.output.width/2-100)<.01);
 await physicalClick(toolbar,state.toolbarView,'[data-action="resume"]');
 await eventually(async()=> (await command('markdown-container.status')).autoScroll,'moved toolbar input');
 await command('markdown-container.autoscroll',false);
 await physicalClick(ui,state.view,'a');
 await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Destination /first"'),'link navigation');
 const assertExternal=async(path,restored=false)=>{
  await eventually(()=>ui.evaluate(`location.pathname===${JSON.stringify(path)}`),'external URL '+path).catch(async error=>{
   console.log('Navigation diagnostics',JSON.stringify({expected:path,page:await command('overlay.page.status',{page:state.page}),
    pointer:await command('overlay.input.pointer'),focus:await command('overlay.focus.get'),
    document:await ui.evaluate('({url:location.href,active:document.activeElement?.outerHTML,link:document.querySelector("a")?.outerHTML,rect:document.querySelector("a")?.getBoundingClientRect().toJSON(),viewport:[innerWidth,innerHeight]})')}));
   const screenshot=await ui.call('Page.captureScreenshot',{format:'png'});await writeFile(join(root,'navigation-failure.png'),Buffer.from(screenshot.data,'base64'));
   throw error;
  });
  if(restored)assert(await ui.evaluate('window.navCached'),'history must exercise BackForwardCache');
  const ticks=await ui.evaluate('Promise.race([new Promise(resolve=>requestAnimationFrame(()=>resolve(true))),new Promise(resolve=>setTimeout(()=>resolve(false),800))])');
  assert(ticks,'restored external compositor must produce animation frames');
  const before=await ui.evaluate('window.navClicks');await physicalClick(ui,state.view,'#count');
  await eventually(()=>ui.evaluate(`window.navClicks===${before+1}`),'real click after '+path);
  await physicalClick(ui,state.view,'#entry');
  await eventually(()=>ui.evaluate('document.activeElement?.id==="entry"'),'input focus after '+path);
  const {request}=await command('overlay.view.frame.request',{view:state.view,maxWidth:800,maxHeight:500});
  try{
   const frame=await eventually(async()=>{const f=await command('overlay.view.frame.poll',{request});return f.ready&&f;},'external Surface');
   const pixels=Buffer.from(frame.data,'base64'),offset=((frame.height-5)*frame.width+frame.width-5)*4;
   assert.deepEqual([...pixels.subarray(offset,offset+4)],path==='/first'?[172,104,36,255]:[36,104,172,255],'Surface must show the destination, not the previous page');
  }finally{await command('overlay.view.frame.cancel',{request}).catch(()=>{});}
 };
 await assertExternal('/first');
 await physicalClick(ui,state.view,'a');
 await assertExternal('/second');
 for(let i=0;i<2;i++){
  await physicalClick(toolbar,state.toolbarView,'[data-action="back"]');await assertExternal('/first',true);
  await physicalClick(toolbar,state.toolbarView,'[data-action="forward"]');await assertExternal('/second',true);
 }
 await physicalClick(toolbar,state.toolbarView,'[data-action="back"]');await assertExternal('/first',true);
 await physicalClick(toolbar,state.toolbarView,'[data-action="back"]');
 await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Markdown acceptance"'),'back restores content');
 await physicalClick(toolbar,state.toolbarView,'[data-action="forward"]');
 await assertExternal('/first');
 await physicalClick(toolbar,state.toolbarView,'[data-action="home"]');
 await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Markdown acceptance"'),'home');
 await physicalClick(toolbar,state.toolbarView,'[data-action="reload"]');
 await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Markdown acceptance"'),'reload restore');
 console.log('PASS host transform; cross-origin cached history, Surface pixels, real clicks/input focus, home/reload');
 await command('overlay.focus.set',{view:state.view});
 for(let i=0;i<3;i++){
  await injectKeys([[162,false],[160,false],[82,false],[82,true],[160,true],[162,true]]);
  const editor=await eventually(async()=>{const s=await command('view-editor.status');return s.view&&s;},'editor shortcut');
  await eventually(()=>painted(editor.view),'editor first frame');
  await ui.evaluate('window.realClicks=0;document.addEventListener("pointerdown",()=>window.realClicks++)');
  await physicalClick(ui,state.view,'h1');
  // The current editor deliberately captures the target body as its move
  // handle. Closing it must restore content input immediately.
  assert.equal(await ui.evaluate('window.realClicks'),0,'active editor mask owns pointer input');
  assert.equal((await command('overlay.focus.get')).view,state.view);
  await command('view-editor.close');
  await physicalClick(ui,state.view,'h1');
  await eventually(()=>ui.evaluate('window.realClicks>0'),'content input after editor close');
 }
 // Hold the switcher open across late content, tab changes and scrolling.
 await command('markdown-container.update',{markdown:'',autoScroll:false});
 await eventually(()=>ui.evaluate('document.querySelector("article").textContent===""'),'empty document');
 await delay(100);
 await injectKeys([[164,false],[83,false],[83,true]]);
 const switcher=await eventually(async()=>{const s=await command('view-switcher.status');return s.active&&s;},'Alt+S');
 await eventually(()=>painted(switcher.view),'switcher frame');
 const switcherUi=await eventually(()=>connect('view_switcher/index.html'),'switcher UI');connections.push(switcherUi);
 const thumbnail=()=>switcherUi.evaluate(`(()=>{const c=document.querySelector('[data-view="${state.view}"] canvas');if(!c||c.width===300)return null;const p=c.getContext('2d').getImageData(0,0,c.width,c.height).data;let hash=2166136261;const colors=new Set();for(let i=0;i<p.length;i+=4){colors.add([p[i],p[i+1],p[i+2],p[i+3]].join(','));for(let j=0;j<4;j++)hash=Math.imul(hash^p[i+j],16777619)>>>0;}return {hash,colors:colors.size};})()`);
 await eventually(async()=>{const frame=await thumbnail();return frame&&frame.colors<=2;},'initial blank thumbnail');
 await command('markdown-container.update',{markdown,autoScroll:false});
 await eventually(()=>switcherUi.evaluate(`(()=>{const c=document.querySelector('[data-view="${state.view}"] canvas');if(!c||c.width===300)return false;const p=c.getContext('2d').getImageData(0,0,c.width,c.height).data;let visible=0;const colors=new Set();for(let i=0;i<p.length;i+=4){if(p[i+3])++visible;colors.add([p[i],p[i+1],p[i+2],p[i+3]].join(','));}return visible>100&&colors.size>10;})()`),'Markdown switcher thumbnail pixels')
  .catch(async error=>{console.log('Switcher thumbnail diagnostics',JSON.stringify({status:await command('view-switcher.status'),canvases:await switcherUi.evaluate('[...document.querySelectorAll(".item")].map(x=>{const c=x.querySelector("canvas");const p=c.getContext("2d").getImageData(0,0,c.width,c.height).data;return {view:x.dataset.view,width:c.width,height:c.height,nonzero:p.reduce((n,v)=>n+(v>0),0)};})')}));throw error;});
 const richFrame=await thumbnail();
 await command('markdown-container.tab.select',{tabId:'other'});
 await eventually(()=>ui.evaluate('document.querySelector("h1")?.textContent==="Updated other tab"'),'tab while switcher open');
 await eventually(async()=>{const frame=await thumbnail();return frame&&frame.hash!==richFrame.hash;},'thumbnail follows tab');
 await command('markdown-container.tab.select',{tabId:'main'});
 await command('markdown-container.resume');
 await eventually(()=>ui.evaluate('document.querySelector(".viewport").scrollTop>5'),'scroll while switcher open');
 const scrollingFrame=await thumbnail();
 await eventually(async()=>{const frame=await thumbnail();return frame&&frame.hash!==scrollingFrame.hash;},'thumbnail follows scrolling');
 assert.equal((await command('view-switcher.status')).error,'');
 assert.equal((await command('overlay.focus.get')).view,state.view);
 await injectKeys([[164,true]]);
 console.log('PASS repeated editor first frame, auxiliary input, Alt+S focus and blank/updated/tab/scrolling thumbnails');
 await command('markdown-container.update',{markdown:'# Loop\n\n'+('line\n\n'.repeat(14)),scrollSpeed:240,scrollPause:60});
 await command('markdown-container.resume');
 const wrapped=await ui.evaluate(`new Promise(resolve=>{let last=0,frames=0;function tick(){const top=document.querySelector('.viewport').scrollTop;if(last>10&&top<last-5)return resolve(true);last=top;if(++frames>500)return resolve(false);requestAnimationFrame(tick)}requestAnimationFrame(tick)})`);
 assert(wrapped,'scroll must loop after bottom pause');
 await command('markdown-container.tab.close',{tabId:'other'});await delay(100);
 assert.equal((await command('markdown-container.tab.list')).tabs.length,1);
 await command('markdown-container.hide');await delay(100);await command('markdown-container.show',{});await delay(100);
 assert.equal((await command('markdown-container.status')).error,'');
 await command('markdown-container.destroy');await eventually(async()=>!(await command('markdown-container.status')).page,'destroy');
 assert(!(await command('overlay.runtime.inventory')).pages.some(p=>p.owner==='markdown-container'));
 console.log('PASS loop, tab close, hide/show and full lifecycle cleanup');
}catch(error){
 const diagnostics={error:String(error),lastClick};
 try{diagnostics.pointer=await command('overlay.input.pointer');diagnostics.focus=await command('overlay.focus.get');diagnostics.markdown=await command('markdown-container.status');}catch{}
 diagnostics.documents=await Promise.all(connections.slice(0,2).map(c=>c.evaluate('({url:location.href,active:document.activeElement?.outerHTML,viewport:[innerWidth,innerHeight],entry:document.querySelector("#entry")?.getBoundingClientRect().toJSON()})').catch(e=>String(e))));
 await writeFile(join(root,'failure.json'),JSON.stringify(diagnostics,null,2));console.log('Failure diagnostics:',JSON.stringify(diagnostics));throw error;
}finally{
 await injectKeys([[164,true],[162,true],[160,true]]);
 execFileSync('python',['-c',pointerSetup+`u.mouse_event(4,0,0,0,0)\nu.SetCursorPos(${pointer[0]},${pointer[1]})`],{windowsHide:true});
 for(const c of connections)c.close();server.close();
 await writeFile(join(root,'host.stderr.log'),stderr);await rm(imageFile,{force:true});
 try{await command('view-editor.close');await command('overlay.shutdown');}catch{}
 const timer=setTimeout(()=>child.kill(),5000);await exited;clearTimeout(timer);
 console.log('Profile:',root);
}
