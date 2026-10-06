// Real Chromium Selection/Range and mouse events against the production caption UI.
// Isolated fixtures: no capture, cloud calls, user transcript or clipboard changes.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {readFile,writeFile,mkdir} from 'node:fs/promises';
import {createServer} from 'node:http';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
const root=resolve(import.meta.dirname,'..'),out=resolve(root,'results/selection');await mkdir(out,{recursive:true});
const rowCases=JSON.parse(await readFile(resolve(root,'results/rows-fixtures.json'),'utf8'));
const assets=new Map();for(const file of ['captions.html','captions.js','common.js','dropdown.js','virtual.mjs','transcript.mjs','style.css']){
 let text=await readFile(resolve(root,'web',file),'utf8');if(file.endsWith('.html'))text=text.replace('<head>','<head><script src="/fixture.js"></script>');assets.set('/'+file,text);
}
const fixture=String.raw`
window.fixture={cursor:300,reset:false,clipboard:'',items:Array.from({length:300},(_,i)=>({key:'test:'+i,stream:'test',device:'测试通道',text:'片段 '+i+'：今天讨论实时字幕、模型推理与科学术语。',localText:'本地原文',source:'local',startMs:i*1500,endMs:i*1500+1000,flags:1,tokens:[],change:i+1})),config:{fontSize:20,opacity:.96,historyLimit:2000,saveTranscript:false,showPartial:true,showTimestamps:true,cloudAsr:{enabled:false},llm:{enabled:false}},status:{phase:'running',session:'selection-test',speakerNames:{},streams:[],elapsedMs:1000,enhancements:{cloud:[],llm:{state:'disabled'}}}};
fixture.revise=(key,text,extra={})=>{const i=fixture.items.findIndex(x=>x.key===key);fixture.items[i]={...fixture.items[i],text,...extra,change:++fixture.cursor};};
fixture.append=()=>{const i=fixture.cursor;fixture.items.push({key:'new:'+i,stream:'test',device:'新字幕',text:'持续收到的新字幕 '+i,source:'local',startMs:i*1500,flags:1,tokens:[],change:++fixture.cursor});};
Object.defineProperty(navigator,'clipboard',{configurable:true,value:{writeText:async text=>fixture.clipboard=text}});
window.overlayHostBridge={request:async(name,args={})=>{
 const f=fixture;if(name==='captions.snapshot'){const reset=!args.after||f.reset;f.reset=false;return structuredClone({reset,cursor:f.cursor,items:reset?f.items:f.items.filter(i=>i.change>args.after),config:f.config,status:f.status});}
 if(name==='captions.clear'){f.items=[];f.cursor++;f.reset=true;return {};}
 if(name==='captions.rows.merge'){f.rowCalls.push({name,args});f.loadRows('merged');return {merged:true};}
 if(name==='captions.rows.split'){f.rowCalls.push({name,args});f.loadRows('initial');return {split:true};}
 return {};
}};
window.selectRows=(a,b=a,backward=false)=>{const first=document.querySelector('[data-key="'+a+'"] .words').firstChild,last=document.querySelector('[data-key="'+b+'"] .words').firstChild;const s=getSelection();s.setBaseAndExtent(backward?last:first,backward?last.length:0,backward?first:last,backward?0:last.length);window.selectedBefore=s.toString();window.pinnedNodes=[first,last];return selectedBefore;};
window.preserve=()=>getSelection().toString()===selectedBefore&&pinnedNodes.every(n=>n.isConnected);
`;
const rowFixture='\nfixture.rowCases='+JSON.stringify(rowCases)+';fixture.rowCalls=[];fixture.loadRows=name=>{fixture.items=structuredClone(fixture.rowCases[name]).map(item=>({...item,change:++fixture.cursor}));fixture.reset=true;};';
const server=createServer((req,res)=>{const path=new URL(req.url,'http://localhost').pathname,data=path==='/fixture.js'?fixture+rowFixture:assets.get(path);if(data===undefined){res.writeHead(404).end();return;}res.setHeader('content-type',path.endsWith('.html')?'text/html; charset=utf-8':path.endsWith('.css')?'text/css':'text/javascript');res.end(data);});await new Promise(r=>server.listen(0,'127.0.0.1',r));
const profile=resolve(out,'edge-profile-'+Date.now());await mkdir(profile,{recursive:true});
const browser=spawn('C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',['--headless=new','--no-first-run','--no-default-browser-check','--disable-extensions','--disable-background-timer-throttling','--disable-renderer-backgrounding','--disable-backgrounding-occluded-windows','--remote-debugging-port=0','--user-data-dir='+profile,'--window-size=900,780','--force-device-scale-factor=1','about:blank'],{stdio:'ignore',windowsHide:true});
let socket,id=0;const pending=new Map(),checks=[];
function call(method,params={}){return new Promise((r,j)=>{const key=++id,timer=setTimeout(()=>{pending.delete(key);j(Error('CDP timeout: '+method));},10000);pending.set(key,m=>{clearTimeout(timer);m.error?j(Error(JSON.stringify(m.error))):r(m.result);});socket.send(JSON.stringify({id:key,method,params}));});}
async function evaluate(expression){const r=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value;}
async function until(expression,label){for(let n=0;n<50;n++){if(await evaluate(expression))return;await delay(80);}throw Error(label||expression);}
async function check(label,expression){assert(await evaluate(expression),label);checks.push(label);console.log('PASS',label);}
async function click(selector){const p=await evaluate(`(()=>{const r=document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2};})()`);await call('Input.dispatchMouseEvent',{type:'mousePressed',button:'left',clickCount:1,...p});await call('Input.dispatchMouseEvent',{type:'mouseReleased',button:'left',clickCount:1,...p});await delay(80);}
try{
 let port;for(let n=0;n<100;n++){try{port=Number((await readFile(resolve(profile,'DevToolsActivePort'),'utf8')).split('\n')[0]);break;}catch{await delay(100);}}assert(port,'isolated browser did not start');
 const target=(await(await fetch('http://127.0.0.1:'+port+'/json')).json()).find(t=>t.type==='page');socket=new WebSocket(target.webSocketDebuggerUrl);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});socket.onmessage=e=>{const m=JSON.parse(e.data);pending.get(m.id)?.(m);pending.delete(m.id);};
 await call('Page.navigate',{url:'http://127.0.0.1:'+server.address().port+'/captions.html'});await until("document.querySelector('[data-key=\"test:299\"] .words')",'initial transcript');
 await check('virtual transcript remains bounded',"document.querySelectorAll('.utterance').length<60");
 await evaluate("fixture.config.llm.enabled=true;fixture.config.llm.timeoutMs=2000;fixture.status.enhancements.llm={state:'error',error:'读取服务响应失败 (12017)'}");
 await until("document.getElementById('serviceSummary').textContent.includes('LLM 超时')",'LLM cancellation is explained');
 await check('two-second LLM cancellation displays a specific remedy',"document.querySelector('#channels').textContent.includes('超时 2 秒')&&document.querySelector('#channels .channel:last-child').title.includes('结束采集后到设置增大 LLM 超时')");
 await evaluate("fixture.config.llm.enabled=false;fixture.status.enhancements.llm={state:'disabled',error:''}");
 await check('unknown identity adds no label to subtitle body',"[...document.querySelectorAll('.bubble')].every(b=>!b.querySelector('.speaker')&&b.querySelector('.speaker-run').textContent===b.querySelector('.words').textContent)");
 await delay(250);
 // A drag must be protected from the initial mouse-down, before a range exists.
 const point=await evaluate(`(()=>{const n=document.querySelector('[data-key="test:299"] .words').firstChild,r=document.createRange();r.setStart(n,0);r.setEnd(n,8);const b=r.getBoundingClientRect();window.dragOriginal=n.data;return {x:b.x+1,y:b.y+b.height/2,endX:b.right-1};})()`);
 await evaluate("window.dragTrace=[];for(const type of ['pointerdown','pointermove','pointerup','selectionchange'])document.addEventListener(type,e=>dragTrace.push({type,target:e.target.className||e.target.nodeName,text:getSelection().toString(),anchor:getSelection().anchorNode?.nodeName,offset:getSelection().anchorOffset}));");
 await call('Input.dispatchMouseEvent',{type:'mousePressed',button:'left',clickCount:1,x:point.x,y:point.y});
 await evaluate("fixture.revise('test:299','第一次修订后的内容');fixture.append()");await delay(400);
 await check('mouse-down protects text before drag completes',"document.querySelector('[data-key=\"test:299\"] .words').textContent===dragOriginal");
 for(let step=1;step<=4;step++)await call('Input.dispatchMouseEvent',{type:'mouseMoved',button:'left',buttons:1,x:point.x+(point.endX-point.x)*step/4,y:point.y});
 await delay(50);await call('Input.dispatchMouseEvent',{type:'mouseReleased',button:'left',clickCount:1,x:point.endX,y:point.y});
 await delay(80);
 await check('mouse drag produces a persistent selection',"!getSelection().isCollapsed&&document.getElementById('selectionStatus').classList.contains('selection-status')");
 await evaluate("window.dragSelection=getSelection().toString();fixture.revise('test:299','最新修订已替换字词和标点。',{speakerBasis:'cloud-sentence',tokens:[{text:'最新修订',speaker:2}]});fixture.status.speakerNames={'test:2':'发言人'};fixture.append()");await delay(400);
 await check('speaker and text revisions preserve dragged text',"getSelection().toString()===dragSelection&&document.querySelector('[data-key=\"test:299\"] .words').textContent===dragOriginal");
 await click('#copy');await check('copy button copies exactly the selection',"fixture.clipboard===dragSelection");
 await evaluate("getSelection().removeAllRanges()");await until("document.querySelector('[data-key=\"test:299\"]').textContent.includes('最新修订')",'release applies latest revision');checks.push('release applies latest queued text and speaker changes');
 await check('sentence attribution is labelled after releasing selected text',"document.querySelector('[data-key=\"test:299\"] .meta').textContent.includes('云句归属')");
 // Reverse, multi-row selection survives row rebuilding, resyncs and virtualization.
 await evaluate("document.getElementById('follow').click()");await delay(250);
 await evaluate("selectRows('test:297','test:298',true);window.scrollBefore=document.getElementById('transcript').scrollTop");await delay(80);
 await evaluate("fixture.revise('test:297','云端修订第一条');fixture.revise('test:298','LLM 修订第二条',{source:'llm'});fixture.revise('test:299','其他行继续实时更新');fixture.config.showTimestamps=false;fixture.append();fixture.reset=true");await delay(400);
 await check('backward multi-row selection survives a full same-session resync',"preserve()");
 await check('unselected rows continue updating',"document.querySelector('[data-key=\"test:299\"] .words').textContent==='其他行继续实时更新'");
 await check('selection pauses automatic following',"Math.abs(document.getElementById('transcript').scrollTop-scrollBefore)<4&&!document.getElementById('follow').hidden");
 await evaluate("document.getElementById('transcript').scrollTop=0");await delay(300);
 await check('scrolling far away retains selected nodes without mounting all history',"preserve()&&document.querySelectorAll('.utterance').length<60&&!!document.querySelector('[data-key=\"test:0\"]')");
 await evaluate("fixture.items=fixture.items.filter(x=>!['test:297','test:298'].includes(x.key));fixture.cursor++;fixture.reset=true;for(let i=0;i<30;i++)fixture.append()");await delay(400);
 await check('history trimming retains selected text until release',"preserve()&&document.querySelectorAll('.utterance').length<60");
 await click('#copy');await check('offscreen selection remains copyable',"fixture.clipboard===selectedBefore");
 await evaluate("getSelection().removeAllRanges()");await until("!document.querySelector('[data-key=\"test:297\"]')&&!document.querySelector('[data-key=\"test:298\"]')",'release removes trimmed rows');
 await click('#follow');await delay(250);await check('return to latest resumes normal virtual rendering',"document.querySelector('.utterance:last-of-type').dataset.key===fixture.items.at(-1).key&&document.querySelectorAll('.utterance').length<60&&!document.getElementById('selectionStatus').classList.contains('selection-status')");
 await evaluate("selectRows(fixture.items.at(-1).key);fixture.status.session='new-meeting';fixture.items=[];fixture.cursor++;fixture.reset=true");await until("!document.querySelector('.utterance')",'new session clears old rows');
 await check('new meeting releases obsolete selection',"getSelection().isCollapsed&&!document.getElementById('selectionStatus').classList.contains('selection-status')");
 await evaluate("fixture.append()");await until("!!document.querySelector('.words')");await evaluate("selectRows(fixture.items.at(-1).key);fixture.status.phase='stopped'");await delay(250);await click('#clear');await until("!document.querySelector('.utterance')",'explicit clear');checks.push('explicit clear removes protected text');
 // These rows come from the actual native row projection, not a hand-written UI merge.
 await call('Emulation.setDeviceMetricsOverride',{width:640,height:650,deviceScaleFactor:1,mobile:false});
 await evaluate("fixture.status.phase='running';fixture.config.fontSize=16;fixture.config.compact=true;fixture.loadRows('initial')");
 await until("document.querySelectorAll('.utterance').length===2");
 await check('cloud sentence fragments render as one bubble per native row',"document.querySelectorAll('.bubble').length===2&&document.querySelector('.words').textContent==='我们今天讨论模型。'");
 await check('each row exposes join control and last row is disabled',"document.querySelectorAll('.join-next').length===2&&!document.querySelector('.join-next').disabled&&document.querySelectorAll('.join-next')[1].disabled");
 await click('.join-next');await until("document.querySelectorAll('.utterance').length===1&&!!document.querySelector('.split-row')");
 await check('join button submits explicit current and next row keys',"fixture.rowCalls.at(-1).name==='captions.rows.merge'&&fixture.rowCalls.at(-1).args.next===fixture.rowCases.initial[1].key");
 await check('manual join keeps complete text and speaker colours without inline identity labels',"[...document.querySelectorAll('.words')].map(x=>x.textContent).join('')==='我们今天讨论模型。下一句。'&&document.querySelectorAll('.bubble').length===1&&document.querySelectorAll('.speaker').length===0&&document.querySelectorAll('.speaker-run').length===2&&new Set([...document.querySelectorAll('.speaker-run')].map(x=>getComputedStyle(x).color)).size===2");
 await evaluate("fixture.loadRows('revised')");await until("[...document.querySelectorAll('.words')].map(x=>x.textContent).join('')==='我们今天讨论新模型。下一句。'");
 await click('#copy');await check('copy uses revised merged display rows',"fixture.clipboard.includes('我们今天讨论新模型。下一句。')&&fixture.clipboard.split('\\n').length===1");
 await click('.source');await check('merged source dialog keeps individual originals',"document.getElementById('versions').open&&document.getElementById('versionPart').options.length===3");
 await evaluate("document.querySelector('#versions details').open=true");
 await click('#versionSpeakers button');
 await check('identity rename remains in details rather than subtitle body',"document.getElementById('rename').open&&document.querySelectorAll('.bubble .speaker').length===0");
 await click('#cancelRename');await click('#closeVersions');
 await click('.split-row');await until("document.querySelectorAll('.utterance').length===2");checks.push('undo restores cloud sentence rows');
 await until("document.getElementById('message').hidden",'success notice dismisses without occupying transcript space');
 await writeFile(resolve(out,'compact-rows.png'),Buffer.from((await call('Page.captureScreenshot')).data,'base64'));
 const measureLayout=()=>evaluate("(()=>{const pane=document.getElementById('transcript'),r=document.querySelector('.utterance').getBoundingClientRect();return {rowHeight:r.height,transcriptHeight:pane.clientHeight,viewportHeight:innerHeight,fontSize:getComputedStyle(document.querySelector('.bubble')).fontSize};})()");
 const compact=await measureLayout();await evaluate("fixture.config.compact=false;fixture.config.fontSize=20;fixture.reset=true");await until("!document.body.classList.contains('compact')");await delay(120);const regular=await measureLayout();
 assert(compact.rowHeight<regular.rowHeight*.8,'compact layout must materially reduce row height');checks.push('compact 16px layout saves over twenty percent row height against regular 20px mode');
 await writeFile(resolve(out,'row-layout.json'),JSON.stringify({compact,regular},null,2));
 await evaluate("fixture.config.compact=true;fixture.config.fontSize=16;fixture.loadRows('contextual')");
 await until("document.querySelector('.source')?.textContent==='AI·上下文'");
 await check('contextual correction is labelled without inserting identity into text',"document.querySelector('.words').textContent==='KDE Plasma'&&!document.querySelector('.bubble .speaker')");
 await click('.source');
 await check('contextual provenance exposes original candidates and inference reason',"document.getElementById('versionLocal').textContent==='KD plus ma'&&document.getElementById('versionCloud').textContent==='凯蒂普拉斯玛'&&document.getElementById('versionNotes').textContent.includes('根据 Linux 桌面上下文和发音')");
 await writeFile(resolve(out,'contextual-correction.png'),Buffer.from((await call('Page.captureScreenshot')).data,'base64'));
 await click('#closeVersions');
 await writeFile(resolve(out,'PASS.json'),JSON.stringify({renderer:'isolated Edge Chromium with production UI modules',checks,passed:true},null,2));console.log('PASS selection regression suite');
}catch(error){console.error(await evaluate("({selection:getSelection().toString(),anchor:getSelection().anchorNode?.nodeName,focus:getSelection().focusNode?.nodeName,trace:window.dragTrace?.slice(-20),scroll:document.getElementById('transcript')?.scrollTop,hint:document.getElementById('selectionStatus')?.outerHTML})"));await writeFile(resolve(out,'failure.png'),Buffer.from((await call('Page.captureScreenshot')).data,'base64'));throw error;}finally{socket?.close();browser.kill();server.closeAllConnections();server.close();}
