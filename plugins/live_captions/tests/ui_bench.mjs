// Isolated renderer fixture: never evaluates benchmark code inside the live host.
import assert from 'node:assert/strict';
import {spawn,execFileSync} from 'node:child_process';
import {readFile,writeFile,mkdir} from 'node:fs/promises';
import {createServer} from 'node:http';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
const root=resolve(import.meta.dirname,'..'),out=resolve(root,'results/hybrid-ui');
const settingsOnly=process.argv.includes('--settings-only'),variants=settingsOnly?['after']:['before','after'];
await mkdir(out,{recursive:true});
const assets=new Map();
for(const variant of variants)for(const file of ['captions.html','settings.html','captions.js','settings.js','common.js','dropdown.js','transcript.mjs','style.css','virtual.mjs']){
  if(variant==='before'&&file==='virtual.mjs')continue;
  let source=variant==='before'?execFileSync('git',['show',':plugins/live_captions/web/'+file],{cwd:resolve(root,'../..'),encoding:'utf8'}):await readFile(resolve(root,'web',file),'utf8');
  if(file.endsWith('.html'))source=source.replace('<head>','<head><script src="/fixture.js"></script>');
  assets.set('/'+variant+'/'+file,source);
}
const fixture=String.raw`
window.fixture={cursor:2000,items:Array.from({length:2000},(_,i)=>({key:'perf:'+i,stream:'perf:'+i%4,device:'测试通道 '+i%4,text:'片段 '+i+'：讨论模型推理、实时字幕与科学术语。'+(' 较长文本用于检验换行。'.repeat(i%5)),localText:'本地原文 '+i,cloudText:'云端候选 '+i,source:i%3?'local':'cloud',startMs:i*1500,endMs:i*1500+1000,flags:1,tokens:[],change:i+1})),calls:[],config:{gpu:0,cpuThreads:2,endpointMs:800,diarChunk:13,boost:2,fontSize:20,opacity:.96,historyLimit:2000,diarization:true,saveTranscript:false,showPartial:true,showTimestamps:true,topmost:true,asrModel:'fixture.gguf',diarModel:'fixture.gguf',hotwords:'Vulkan\nASR',language:'',devices:[],cloudAsr:{enabled:false,protocol:'dashscope',endpoint:'',model:'',apiKey:'',apiKeySet:false,language:'',timeoutMs:15000,chunkSeconds:10},llm:{enabled:false,endpoint:'',model:'',apiKey:'',apiKeySet:false,timeoutMs:15000,mode:'merge',maxTokens:2048}},status:{phase:'idle',speakerNames:{},streams:[],elapsedMs:0,enhancements:{cloud:[],llm:{state:'disabled'}}}};
fixture.bump=()=>{const item=fixture.items.at(-1);item.change=++fixture.cursor;item.text+=' 更新';};
window.overlayHostBridge={request:async(name,args={})=>{
 const f=fixture;f.calls.push(name);if(f.calls.length>1000)f.calls.shift();
 if(name==='captions.snapshot')return structuredClone({reset:!args.after,cursor:f.cursor,items:!args.after?f.items:f.items.filter(i=>i.change>args.after),config:f.config,status:f.status});
 if(name==='captions.config.get')return structuredClone(f.config);
 if(name==='captions.config.set'){for(const [key,value] of Object.entries(args.config))f.config[key]=value;return structuredClone(f.config);}
 if(name==='captions.status')return structuredClone({...f.status,services:{asr:f.config.cloudAsr.enabled,llm:f.config.llm.enabled}});
 if(name==='captions.devices')return Array.from({length:12},(_,i)=>({id:'device'+i,kind:i%2+1,label:'测试音频设备 '+i,isDefault:i<2}));
 if(name==='captions.revision.select'){const item=f.items.find(i=>i.key===args.key);item.text=args.source==='local'?item.localText:item.cloudText;item.change=++f.cursor;return {};}
 if(name==='captions.services.disable'){if(args.service!=='llm')f.config.cloudAsr.enabled=false;if(args.service!=='asr')f.config.llm.enabled=false;return structuredClone(f.config);}
 return {};
}};
window.measure=async(selector)=>{
 const pane=document.querySelector(selector),frames=[],work=[],longTasks=[];let maxRows=0,n=0,last;
 const observer=new PerformanceObserver(list=>longTasks.push(...list.getEntries().map(e=>e.duration)));observer.observe({type:'longtask'});
 pane.dispatchEvent(new WheelEvent('wheel',{deltaY:-100}));pane.scrollTop=0;
 await new Promise(r=>requestAnimationFrame(()=>requestAnimationFrame(r)));
 await new Promise(resolve=>{function step(now){if(last)frames.push(now-last);last=now;const start=performance.now();
 pane.scrollTop=(.5-.5*Math.cos(n*.11))*Math.max(0,pane.scrollHeight-pane.clientHeight);if(n%12===0)fixture.bump();
 maxRows=Math.max(maxRows,pane.querySelectorAll('.utterance').length);work.push(performance.now()-start);
 if(++n<360)requestAnimationFrame(step);else resolve();}requestAnimationFrame(step);});
 observer.disconnect();frames.sort((a,b)=>a-b);work.sort((a,b)=>a-b);
 return {frames:frames.length,frameP50:frames[Math.floor(frames.length*.5)],frameP95:frames[Math.floor(frames.length*.95)],frameMax:Math.max(...frames),scrollScriptP95:work[Math.floor(work.length*.95)],longTasks:longTasks.length,longTaskMs:longTasks.reduce((a,b)=>a+b,0),maxMountedRows:maxRows,viewport:pane.clientHeight,scrollHeight:pane.scrollHeight};
};`;
const server=createServer((req,res)=>{const path=new URL(req.url,'http://localhost').pathname,data=path==='/fixture.js'?fixture:assets.get(path);if(data===undefined){res.writeHead(404).end();return;}res.setHeader('content-type',path.endsWith('.html')?'text/html; charset=utf-8':path.endsWith('.css')?'text/css':'text/javascript');res.end(data);});
await new Promise(r=>server.listen(0,'127.0.0.1',r));
const origin='http://127.0.0.1:'+server.address().port,profile=resolve(out,'edge-profile-'+Date.now());await mkdir(profile,{recursive:true});
const browser=spawn('C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',['--headless=new','--no-first-run','--no-default-browser-check','--disable-extensions','--disable-background-timer-throttling','--disable-renderer-backgrounding','--disable-backgrounding-occluded-windows','--remote-debugging-port=0','--user-data-dir='+profile,'--window-size=900,780','--force-device-scale-factor=1','about:blank'],{stdio:'ignore',windowsHide:true});
let socket,id=0;const pending=new Map();
function call(method,params={}){return new Promise((resolve,reject)=>{const key=++id,timer=setTimeout(()=>{pending.delete(key);reject(Error('CDP timeout '+method));},15000);pending.set(key,r=>{clearTimeout(timer);r.error?reject(Error(JSON.stringify(r.error))):resolve(r.result);});socket.send(JSON.stringify({id:key,method,params}));});}
async function evaluate(expression){const r=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value;}
async function until(expression){for(let n=0;n<80;n++){if(await evaluate(expression))return;await delay(100);}throw Error('Page condition timed out: '+expression+' '+JSON.stringify(await evaluate('({url:location.href,body:document.body.innerText,fixture:!!window.fixture,calls:window.fixture?.calls})')));}
const results={renderer:'Microsoft Edge headless; isolated pages, no host/ASR load',viewport:{width:900,height:780},rows:2000,devices:12,cases:[],checks:[]};
try{
 let port;for(let n=0;n<100;n++){try{port=Number((await readFile(resolve(profile,'DevToolsActivePort'),'utf8')).split('\n')[0]);break;}catch{await delay(100);}}assert(port,'headless debugger did not start');
 const target=(await (await fetch('http://127.0.0.1:'+port+'/json')).json()).find(t=>t.type==='page'&&t.url==='about:blank');assert(target,'isolated browser page missing');socket=new WebSocket(target.webSocketDebuggerUrl);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});socket.onmessage=e=>{const m=JSON.parse(e.data);pending.get(m.id)?.(m);pending.delete(m.id);};
 for(const variant of variants)for(const page of settingsOnly?['settings']:['captions','settings']){
  const began=Date.now();await call('Page.navigate',{url:origin+'/'+variant+'/'+page+'.html'});await until(page==='captions'?"document.querySelectorAll('.utterance').length>0":"document.querySelectorAll('.device-row').length===12");
  const initialMs=Date.now()-began;await delay(300);
  if(page==='captions')await evaluate("fixture.status.phase='running'");
  if(page==='settings'&&variant==='after')await evaluate("document.getElementById('cloudEnabled').click();document.getElementById('llmEnabled').click();");
  const measure=settingsOnly?{}:await evaluate('measure('+JSON.stringify(page==='captions'?'#transcript':'main.settings')+')');results.cases.push({variant,page,initialMs,...measure});if(!settingsOnly)console.log('MEASURE',variant,page,JSON.stringify(measure));
  if(variant==='after'&&page==='captions'){
   assert(measure.maxMountedRows<60,'virtual transcript mounted too many rows');
   await evaluate("document.getElementById('transcript').scrollTop=0");await delay(250);
   const anchor=await evaluate("({key:document.querySelector('.utterance').dataset.key,y:document.getElementById('transcript').scrollTop})");await evaluate('fixture.bump()');await delay(1300);
   const changed=await evaluate("({key:document.querySelector('.utterance').dataset.key,y:document.getElementById('transcript').scrollTop})");assert.equal(changed.key,anchor.key);assert(Math.abs(changed.y-anchor.y)<3);results.checks.push('late revision preserves scroll anchor');
   await evaluate("document.querySelector('.source').click()");assert(await evaluate("document.getElementById('versions').open"));await evaluate("document.getElementById('useLocal').click()");await until("fixture.calls.includes('captions.revision.select')");results.checks.push('source dialog and local restore');
   await evaluate("document.getElementById('follow').click()");await delay(350);assert(await evaluate("document.querySelector('#transcript .utterance:last-of-type').dataset.key==='perf:1999'"));results.checks.push('return to latest mounts final row');
  }
  if(variant==='after'&&page==='settings'){
   assert(await evaluate("!document.getElementById('cloudFields').hidden&&!document.getElementById('llmFields').hidden"));
   assert(await evaluate("document.getElementById('cloudSemantic').checked&&document.getElementById('cloudSentenceSpeakers').checked&&getComputedStyle(document.getElementById('chunkField')).display==='none'&&getComputedStyle(document.getElementById('semanticField')).display!=='none'"));results.checks.push('legacy config fills defaults and only renders streaming controls');
   await evaluate("document.getElementById('cloudSemantic').click();document.getElementById('cloudSentenceSpeakers').click()");
   await evaluate("document.getElementById('cloudEndpoint').value='wss://example.invalid/asr';document.getElementById('cloudModel').value='asr-test';document.getElementById('llmEndpoint').value='https://example.invalid/llm';document.getElementById('llmModel').value='llm-test';document.getElementById('save').click()");await until("fixture.config.cloudAsr.enabled&&fixture.config.llm.enabled");
   assert(await evaluate("fixture.config.cloudAsr.semanticPunctuation===false&&fixture.config.cloudAsr.sentenceSpeakers===false&&!document.getElementById('cloudSentenceSpeakers').checked"));results.checks.push('sentence switches save and refill independently');
   assert(await evaluate("fixture.config.llm.contextTurns===12&&fixture.config.llm.contextSeconds===120&&fixture.config.llm.contextChars===6000&&fixture.config.compact===true"));results.checks.push('context and compact defaults reach native config payload');
   await evaluate("document.getElementById('llmContextTurns').value='20';document.getElementById('llmContextSeconds').value='180';document.getElementById('llmContextChars').value='8000'");
   await evaluate("document.getElementById('cloudSemantic').click();document.getElementById('cloudSentenceSpeakers').click();document.getElementById('save').click()");await until("fixture.config.cloudAsr.semanticPunctuation&&fixture.config.cloudAsr.sentenceSpeakers");
   assert(await evaluate("fixture.config.llm.contextTurns===20&&fixture.config.llm.contextSeconds===180&&fixture.config.llm.contextChars===8000"));results.checks.push('context limits are editable and preserved on save');
   await evaluate("document.getElementById('llmMode').value='context';document.getElementById('llmMode').dispatchEvent(new Event('change'));document.getElementById('save').click()");await until("fixture.config.llm.mode==='context'");assert(await evaluate("document.getElementById('llmMode').value==='context'"));results.checks.push('contextual correction mode saves and refills independently');
   if(settingsOnly){await evaluate("document.getElementById('semanticField').scrollIntoView({block:'center'})");await delay(150);await writeFile(resolve(out,'sentence-controls.png'),Buffer.from((await call('Page.captureScreenshot')).data,'base64'));}
   await evaluate("document.getElementById('cloudProtocol').value='transcriptions';document.getElementById('cloudProtocol').dispatchEvent(new Event('change'))");
   assert(await evaluate("getComputedStyle(document.getElementById('semanticField')).display==='none'&&getComputedStyle(document.getElementById('chunkField')).display!=='none'&&document.getElementById('cloudHelp').textContent.includes('segment')"));results.checks.push('HTTP hides semantic request and explains segment fallback');
   await evaluate("fixture.config.cloudAsr.enabled=false;fixture.config.llm.enabled=false");await delay(1800);assert(await evaluate("!document.getElementById('cloudEnabled').checked&&!document.getElementById('llmEnabled').checked"));results.checks.push('independent configuration and external disable synchronization');await evaluate("document.querySelector('main.settings').scrollTop=0");
  }
  if(variant==='after')await writeFile(resolve(out,(settingsOnly?'sentence-':'isolated-')+page+'.png'),Buffer.from((await call('Page.captureScreenshot')).data,'base64'));
 }
 await writeFile(resolve(out,settingsOnly?'sentence-settings.json':'renderer-performance.json'),JSON.stringify(results,null,2));console.log(settingsOnly?'PASS isolated sentence settings controls':'PASS isolated UI behavior and performance',JSON.stringify(results.checks));
}finally{socket?.close();browser.kill();server.closeAllConnections();server.close();}
