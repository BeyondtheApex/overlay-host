// Actual Win32 input through the installed Overlay. Does not save configuration.
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {writeFile,mkdir} from 'node:fs/promises';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../../mcp_gateway/host-client.mjs';
import {geometry,corners} from '../../view_editor/geometry.mjs';
const host=new HostClient(43127,10000);await host.connect();
async function command(name,args={}){const r=await host.request(name,args);if(r.code)throw Error(r.error);return JSON.parse(r.result||'null');}
const sockets=[];
async function page(name){
 const target=(await(await fetch('http://127.0.0.1:9222/json')).json()).find(t=>t.url===`ovl-plugin://live-captions/web/${name}.html`);assert(target);
 const socket=new WebSocket(target.webSocketDebuggerUrl);sockets.push(socket);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});let id=0;const pending=new Map();
 socket.onmessage=e=>{const m=JSON.parse(e.data);pending.get(m.id)?.(m);pending.delete(m.id);};
 return {async evaluate(expression){const key=++id;const reply=new Promise((r,j)=>{const timer=setTimeout(()=>{pending.delete(key);j(Error('CDP timed out'));},8000);pending.set(key,m=>{clearTimeout(timer);m.error?j(Error(JSON.stringify(m.error))):r(m.result);});});socket.send(JSON.stringify({id:key,method:'Runtime.evaluate',params:{expression,returnByValue:true,awaitPromise:true}}));const r=await reply;if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value;}};
}
const python=process.env.PYTHON||'C:/ProgramData/miniconda3/python.exe';
const setup=`import ctypes,time\nfrom ctypes import wintypes\nu=ctypes.windll.user32\nu.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))\nu.FindWindowW.argtypes=[ctypes.c_wchar_p,ctypes.c_wchar_p]\nu.FindWindowW.restype=ctypes.c_void_p\nu.ClientToScreen.argtypes=[ctypes.c_void_p,ctypes.POINTER(wintypes.POINT)]\n`;
const pointer=JSON.parse(execFileSync(python,['-c',setup+'p=wintypes.POINT()\nu.GetCursorPos(ctypes.byref(p))\nprint([p.x,p.y])'],{encoding:'utf8',windowsHide:true}));
let lastInput;
async function input(ui,view,selector,wheel=false){
 await ui.evaluate(`document.querySelector(${JSON.stringify(selector)}).scrollIntoView({block:${JSON.stringify(selector.includes('-list')?'nearest':'center')}})`);await delay(100);
 const uv=await ui.evaluate(`(()=>{const r=document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect();return [(r.x+r.width/2)/innerWidth,(r.y+r.height/2)/innerHeight]})()`);
 const p=corners(geometry(await command('overlay.scene.query'),view)),x=p[0][0]+uv[0]*(p[1][0]-p[0][0])+uv[1]*(p[3][0]-p[0][0]),y=p[0][1]+uv[0]*(p[1][1]-p[0][1])+uv[1]*(p[3][1]-p[0][1]);
 lastInput={selector,uv,x,y};
 execFileSync(python,['-c',setup+`w=u.FindWindowW(None,'Overlay Host')\nassert w\np=wintypes.POINT(${Math.round(x)},${Math.round(y)})\nu.ClientToScreen(w,ctypes.byref(p))\nu.SetCursorPos(p.x,p.y)\ntime.sleep(.1)\n`+(wheel?'u.mouse_event(0x0800,0,0,ctypes.c_uint32(-480).value,0)':'u.mouse_event(2,0,0,0,0)\ntime.sleep(.03)\nu.mouse_event(4,0,0,0,0)')],{windowsHide:true});await delay(180);
}
async function keys(...codes){execFileSync(resolve(import.meta.dirname,'../../../build/overlay_input_injector.exe'),codes.flatMap(code=>[String(code),'0',String(code),'1']),{windowsHide:true});await delay(100);}
async function choose(ui,view,id,value){
 await ui.evaluate("window.__menuEvents=[];window.__menuProbe?.abort();window.__menuProbe=new AbortController();for(const type of ['pointerdown','click','scroll','focusin','blur'])window.addEventListener(type,e=>{window.__menuEvents.push([type,e.target.id||e.target.nodeName,document.querySelector('.dropdown-menu')?.id]);},{capture:true,signal:window.__menuProbe.signal});");
 await input(ui,view,'#'+id+'-trigger');
 const bounds=await ui.evaluate(`(()=>{const m=document.getElementById('${id}-list'),r=m?.getBoundingClientRect();return r&&{x:r.x,y:r.y,right:r.right,bottom:r.bottom,width:innerWidth,height:innerHeight,count:document.querySelectorAll('.dropdown-menu').length}})()`);
 const events=await ui.evaluate("window.__menuEvents");
 assert(bounds&&bounds.count===1&&bounds.x>=0&&bounds.y>=0&&bounds.right<=bounds.width+1&&bounds.bottom<=bounds.height+1,'menu must remain inside the Overlay viewport: '+JSON.stringify({id,bounds,events,lastInput}));
 await input(ui,view,`#${id}-list [data-value=${JSON.stringify(value)}]`);
 const selection=await ui.evaluate(`window.__menuProbe.abort();({value:document.getElementById('${id}').value,label:document.getElementById('${id}-trigger').textContent,expected:document.getElementById('${id}').selectedOptions[0].textContent,open:!!document.querySelector('.dropdown-menu'),events:window.__menuEvents})`);
 assert(selection.value===value&&selection.label===selection.expected&&!selection.open,'custom dropdown selection: '+JSON.stringify({id,selection,lastInput}));
}
let settings,captions,original,checked;
const inventory=await command('overlay.runtime.inventory'),focus=await command('overlay.focus.get');
const viewFor=name=>inventory.views.find(v=>v.owner==='live-captions'&&!v.overlayParent&&inventory.pages.find(p=>p.id===v.page)?.url.endsWith(`/${name}.html`));
const sv=viewFor('settings'),cv=viewFor('captions');assert(sv&&cv);
let resized=false;
try{
 settings=await page('settings');captions=await page('captions');
 assert(!await captions.evaluate("!!document.querySelector('dialog[open]')"),'close open dialogs before running input test');
 assert(!await settings.evaluate("document.getElementById('fields').disabled"),'settings must be editable');
 original={settings:await settings.evaluate("({scroll:document.querySelector('main.settings').scrollTop,focus:document.activeElement.id,values:[...document.querySelectorAll('select')].map(e=>[e.id,e.value]),cloud:document.getElementById('cloudEnabled').checked,llm:document.getElementById('llmEnabled').checked})"),captions:await captions.evaluate("({scroll:document.querySelector('main').scrollTop,focus:document.activeElement.id,values:[...document.querySelectorAll('select')].map(e=>[e.id,e.value])})")};
 await command('captions.settings.open');await delay(250);
 // The user's desktop output may be clipped. Keep physical test clicks visible,
 // then restore the view; never alter their global output clipping preference.
 const g=geometry(await command('overlay.scene.query'),sv.id),p=corners(g);
 const available=g.output.height*(g.output.clip[1]+g.output.clip[3])-p[0][1]-16;
 if(available<sv.transform[5]){const matrix=[...sv.transform],height=Math.max(240,Math.floor(available));matrix[13]+=(matrix[5]-height)/2;matrix[5]=height;await command('overlay.view.transform',{view:sv.id,matrix});resized=true;await delay(300);}
 for(const [ui,view] of [[settings,sv],[captions,cv]]){assert.equal(await ui.evaluate("document.querySelector('.shell').getAttribute('data-ovl-input')"),'capture');const r=await command('overlay.page.input.regions',{page:view.page});assert.equal(r.regions.length,1);assert(r.regions[0].capture);}
 const checkbox='.device-row input[type=checkbox]';checked=await settings.evaluate(`document.querySelector(${JSON.stringify(checkbox)}).checked`);
 await input(settings,sv.id,checkbox);assert.equal(await settings.evaluate(`document.querySelector(${JSON.stringify(checkbox)}).checked`),!checked,'Win32 checkbox click');
 await input(settings,sv.id,checkbox);assert.equal(await settings.evaluate(`document.querySelector(${JSON.stringify(checkbox)}).checked`),checked,'checkbox restored');
 await input(settings,sv.id,'.device-row input[type=text]');assert(await settings.evaluate("document.activeElement.matches('.device-row input[type=text]')"),'Win32 text field focus');assert.equal((await command('overlay.focus.get')).view,sv.id);
 await settings.evaluate("document.querySelector('main.settings').scrollTop=0");await input(settings,sv.id,'main.settings',true);const scroll=await settings.evaluate("document.querySelector('main.settings').scrollTop");assert(scroll>0,'Win32 wheel scrolling');
 for(const ui of [settings,captions])assert(await ui.evaluate("[...document.querySelectorAll('select')].every(e=>e.hidden&&!e.getClientRects().length&&document.getElementById(e.id+'-trigger').getAttribute('role')==='combobox')"),'no native dropdown surface');
 await settings.evaluate("for(const id of ['cloudEnabled','llmEnabled']){const e=document.getElementById(id);e.checked=true;e.dispatchEvent(new Event('change',{bubbles:true}));}");
 for(const [id,value] of [['gpu','-1'],['language','custom'],['cloudProtocol','transcriptions'],['llmMode','format']])await choose(settings,sv.id,id,value);
 assert(await settings.evaluate("!document.getElementById('languageCode').hidden&&!document.getElementById('chunkField').hidden"),'dependent fields follow menu selection');
 await input(settings,sv.id,'#language-trigger');await keys(36,40,13);assert.equal(await settings.evaluate("document.getElementById('language').value"),'zh','Home/Down/Enter keyboard selection');
 await input(settings,sv.id,'#language-trigger');await keys(35,27);assert.equal(await settings.evaluate("document.getElementById('language').value"),'zh','Escape cancels selection');assert(!await settings.evaluate("!!document.querySelector('.dropdown-menu')"));
 await input(settings,sv.id,'#language-trigger');const before=await settings.evaluate("document.querySelector('main.settings').scrollTop");await input(settings,sv.id,'#language-list',true);assert.equal(await settings.evaluate("document.querySelector('main.settings').scrollTop"),before,'menu wheel does not scroll form');assert(await settings.evaluate("document.getElementById('language-list').scrollTop>0"),'long menu scrolls');await keys(9);assert(!await settings.evaluate("!!document.querySelector('.dropdown-menu')"),'Tab dismisses menu');
 await input(settings,sv.id,'#gpu-trigger');await keys(67,13);assert.equal(await settings.evaluate("document.getElementById('gpu').value"),'-1','typeahead selects CPU');
 await input(settings,sv.id,'#gpu-trigger');await input(settings,sv.id,'h1');assert(!await settings.evaluate("!!document.querySelector('.dropdown-menu')"),'outside pointer dismisses menu');
 await input(settings,sv.id,'#gpu-trigger');await settings.evaluate("document.getElementById('fields').disabled=true");await delay(20);assert(await settings.evaluate("document.getElementById('gpu-trigger').matches(':disabled')&&!document.querySelector('.dropdown-menu')"),'disabled fieldset closes menu');await settings.evaluate("document.getElementById('fields').disabled=false");
 await input(settings,sv.id,'#gpu-trigger');await settings.evaluate("document.querySelector('main.settings').scrollTop+=20");await delay(50);assert(!await settings.evaluate("!!document.querySelector('.dropdown-menu')"),'page scrolling closes anchored menu');
 assert.equal((await command('overlay.page.input.regions',{page:sv.page})).regions.length,1,'custom menus do not expand host input regions');
 await command('captions.settings.close');await command('captions.show');await delay(180);
 await choose(captions,cv.id,'format','json');
 assert(await captions.evaluate("!!document.querySelector('.source')"),'existing transcript required for dialog checks');
 await input(captions,cv.id,'.source');assert(await captions.evaluate("document.getElementById('versions').open"),'Win32 source dialog');
 await input(captions,cv.id,'#closeVersions');assert(!await captions.evaluate("document.getElementById('versions').open"),'Win32 source dialog close');
 await input(captions,cv.id,'.speaker');assert(await captions.evaluate("document.getElementById('rename').open&&document.activeElement.id==='speakerName'"),'Win32 rename dialog focus');
 await input(captions,cv.id,'#cancelRename');assert(!await captions.evaluate("document.getElementById('rename').open"),'Win32 rename cancel');
 const out=resolve(import.meta.dirname,'../results/scroll');await mkdir(out,{recursive:true});await writeFile(resolve(out,'input-host.json'),JSON.stringify({passed:true,checks:['single input region on both installed pages','Win32 checkbox click and restore','Win32 field and Overlay focus','Win32 wheel scrolling','five page-local dropdowns with Win32 selection','menu viewport bounds and form change handlers','Home/End/arrows/Enter/Escape/Tab/typeahead','menu wheel containment','dismiss on outside click, scroll and fieldset disable','Win32 source dialog open/close','Win32 speaker rename focus/cancel'],scroll},null,2));console.log('PASS installed Overlay Win32 dropdowns, keyboard, input, scroll and dialogs');
}finally{
 try{if(resized){await command('overlay.view.transform',{view:sv.id,matrix:sv.transform});await delay(200);}if(original){if(checked!==undefined)await settings.evaluate(`{const e=document.querySelector('.device-row input[type=checkbox]');if(e.checked!==${checked})e.click();}`);await settings.evaluate(`window.__menuProbe?.abort();document.getElementById('fields').disabled=false;for(const [id,checked] of [['cloudEnabled',${original.settings.cloud}],['llmEnabled',${original.settings.llm}]]){const e=document.getElementById(id);e.checked=checked;e.dispatchEvent(new Event('change',{bubbles:true}));}`);await captions.evaluate("window.__menuProbe?.abort();document.querySelectorAll('dialog[open]').forEach(d=>d.close())");for(const [ui,s] of [[settings,original.settings],[captions,original.captions]])await ui.evaluate(`for(const [id,value] of ${JSON.stringify(s.values)}){const e=document.getElementById(id);e.value=value;e.dispatchEvent(new Event('change',{bubbles:true}));}document.getElementById(${JSON.stringify(s.focus)})?.focus({preventScroll:true});document.querySelector('main').scrollTop=${s.scroll}`);await command(sv.visible?'captions.settings.open':'captions.settings.close');await command(cv.visible?'captions.show':'captions.hide');if(focus?.view)await command('overlay.focus.set',{view:focus.view});}}finally{execFileSync(python,['-c',setup+`u.SetCursorPos(${pointer[0]},${pointer[1]})`],{windowsHide:true});for(const socket of sockets)socket.close();host.close();}
}
