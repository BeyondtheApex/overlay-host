// Measures actual host Present submissions during CEF wheel scrolling, not just RAF.
import {writeFile,mkdir} from 'node:fs/promises';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import assert from 'node:assert/strict';
import {HostClient} from '../../mcp_gateway/host-client.mjs';
const out=resolve(import.meta.dirname,'../results/scroll');await mkdir(out,{recursive:true});
const host=new HostClient(43127,10000);await host.connect();
async function command(name,args={}){const r=await host.request(name,args);if(r.code)throw Error(r.error);return JSON.parse(r.result||'null');}
await command('captions.settings.open');
const target=(await(await fetch('http://127.0.0.1:9222/json')).json()).find(t=>t.url==='ovl-plugin://live-captions/web/settings.html');assert(target);
const socket=new WebSocket(target.webSocketDebuggerUrl);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});let id=0;const pending=new Map();
socket.onmessage=e=>{const m=JSON.parse(e.data);pending.get(m.id)?.(m);pending.delete(m.id);};
function call(method,params={}){return new Promise((r,j)=>{const key=++id,t=setTimeout(()=>j(Error(method+' timed out')),12000);pending.set(key,m=>{clearTimeout(t);m.error?j(Error(JSON.stringify(m.error))):r(m.result);});socket.send(JSON.stringify({id:key,method,params}));});}
async function evaluate(expression){const r=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value;}
const results=[];const original=await evaluate("({mode:document.querySelector('.shell').getAttribute('data-ovl-input'),scroll:document.querySelector('main.settings').scrollTop})");
try{
 for(const variant of ['capture-children','capture','capture-stable-layout']){
  const mode=variant==='capture-children'?variant:'capture';
  await evaluate(`document.getElementById('scrollProbeStyle')?.remove();if(${JSON.stringify(variant)}==='capture-stable-layout'){const s=document.createElement('style');s.id='scrollProbeStyle';s.textContent='main.settings>fieldset>section{content-visibility:visible;contain-intrinsic-size:none}';document.head.append(s);}`);
  await evaluate(`document.querySelector('.shell').setAttribute('data-ovl-input',${JSON.stringify(mode)});document.querySelector('main.settings').scrollTop=0;`);await delay(300);
  await evaluate(`window.__scrollProbe={frames:[],syncs:0,regions:0,bytes:0};window.__oldSync=overlay.input.__syncRegions;overlay.input.__syncRegions=function(payload){const s=window.__scrollProbe;s.syncs++;s.regions=Math.max(s.regions,JSON.parse(payload).regions.length);s.bytes+=payload.length;return window.__oldSync(payload);};window.__scrollActive=true;{let last;function step(t){if(!window.__scrollActive)return;if(last)window.__scrollProbe.frames.push(t-last);last=t;requestAnimationFrame(step);}requestAnimationFrame(step);}`);
  const gesture=call('Input.synthesizeScrollGesture',{x:380,y:400,yDistance:-2000,speed:600,preventFling:true,gestureSourceType:'mouse'});
  const times=[],rpc=[];let lastId=-1;const start=performance.now();
  while(performance.now()-start<4000){const a=performance.now(),s=await command('overlay.frame.status');rpc.push(performance.now()-a);if(s.phase==='presented'&&s.id!==lastId){times.push(performance.now()-start);lastId=s.id;}await delay(4);}
  await gesture;
  const page=await evaluate("window.__scrollActive=false;overlay.input.__syncRegions=window.__oldSync;({...window.__scrollProbe,scrollTop:document.querySelector('main.settings').scrollTop})");
  const intervals=times.slice(1).map((t,i)=>t-times[i]).sort((a,b)=>a-b);page.frames.sort((a,b)=>a-b);rpc.sort((a,b)=>a-b);
  const result={variant,mode,presentedSamples:times.length,observedPresentFps:(times.length-1)*1000/(times.at(-1)-times[0]),presentIntervalP50:intervals[Math.floor(intervals.length*.5)],presentIntervalP95:intervals[Math.floor(intervals.length*.95)],rafP95:page.frames[Math.floor(page.frames.length*.95)],rpcP95:rpc[Math.floor(rpc.length*.95)],syncCalls:page.syncs,maxInputRegions:page.regions,regionBytes:page.bytes,scrollTop:page.scrollTop};results.push(result);console.log(JSON.stringify(result));
  if(mode==='capture'){assert.equal(page.regions,1,'scrolling must retain one panel input region');assert(page.scrollTop>0,'CEF wheel must scroll the installed settings');assert(times.length>1,'host must present scrolling frames');}
 }
 await writeFile(resolve(out,'host-scroll.json'),JSON.stringify(results,null,2));
}finally{try{await evaluate(`window.__scrollActive=false;if(window.__oldSync)overlay.input.__syncRegions=window.__oldSync;document.getElementById('scrollProbeStyle')?.remove();document.querySelector('.shell').setAttribute('data-ovl-input','capture');document.querySelector('main.settings').scrollTop=${original.scroll};`);}finally{socket.close();host.close();}}
