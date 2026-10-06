// Bounded checks of the actual installed CEF pages, without synthetic transcripts.
import assert from 'node:assert/strict';
import {writeFile,mkdir} from 'node:fs/promises';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../../mcp_gateway/host-client.mjs';
const out=resolve(import.meta.dirname,'../results/hybrid-ui');await mkdir(out,{recursive:true});
const host=new HostClient(43127,10000);await host.connect();
async function command(name,args={}){const r=await host.request(name,args);if(r.code)throw Error(r.error);return JSON.parse(r.result||'null');}
const sockets=[];
async function page(name){
  const targets=await(await fetch('http://127.0.0.1:9222/json')).json(),target=targets.find(t=>t.url==='ovl-plugin://live-captions/web/'+name+'.html');assert(target,'CEF page missing: '+name);
  const socket=new WebSocket(target.webSocketDebuggerUrl);sockets.push(socket);await new Promise((r,j)=>{socket.onopen=r;socket.onerror=j;});
  let id=0;const pending=new Map();socket.onmessage=e=>{const m=JSON.parse(e.data);pending.get(m.id)?.(m);pending.delete(m.id);};
  const call=(method,params={})=>new Promise((r,j)=>{const key=++id,t=setTimeout(()=>{pending.delete(key);j(Error('CDP timeout '+method));},8000);pending.set(key,m=>{clearTimeout(t);m.error?j(Error(JSON.stringify(m.error))):r(m.result);});socket.send(JSON.stringify({id:key,method,params}));});
  return {call,async evaluate(expression){const r=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value;}};
}
try{
  assert(!['loading','running','stopping'].includes((await command('captions.status')).phase),'capture must be stopped');
  const config=await command('captions.config.get');assert(!config.cloudAsr.enabled&&!config.llm.enabled&&!config.cloudAsr.apiKeySet&&!config.llm.apiKeySet,'test keys/services must be cleared');
  await command('captions.show');await command('captions.settings.open');await delay(500);
  const captions=await page('captions'),settings=await page('settings');
  await captions.call('Page.reload');await settings.call('Page.reload');await delay(450);
  const inventory=await command('overlay.runtime.inventory'),views=inventory.views.filter(v=>v.owner==='live-captions'&&!v.overlayParent);assert.equal(views.length,2);assert(views.every(v=>v.interactive&&v.canFocus));
  assert(await settings.evaluate("document.querySelectorAll('.device-row').length>0"));
  await settings.evaluate("document.getElementById('cloudEnabled').click();document.getElementById('llmEnabled').click();document.getElementById('cloudEndpoint').focus()");
  await settings.call('Input.insertText',{text:'wss://fixture.invalid/asr'});
  assert(await settings.evaluate("document.activeElement.id==='cloudEndpoint'&&document.getElementById('cloudEndpoint').value==='wss://fixture.invalid/asr'&&!document.getElementById('cloudFields').hidden&&!document.getElementById('llmFields').hidden"));
  await settings.evaluate("document.getElementById('cloudEndpoint').value='';document.querySelector('main.settings').scrollTop=0");
  const bounds=await settings.evaluate("(()=>{const r=document.querySelector('main.settings').getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2};})()");
  await settings.call('Input.dispatchMouseEvent',{type:'mouseWheel',...bounds,deltaX:0,deltaY:550});await delay(300);
  assert(await settings.evaluate("document.querySelector('main.settings').scrollTop>0"),'CEF wheel did not scroll settings');
  const measured=await settings.evaluate(`new Promise(resolve=>{
    const pane=document.querySelector('main.settings'),frames=[];let previous,count=0,done=false;
    const finish=()=>{if(done)return;done=true;frames.sort((a,b)=>a-b);resolve({frames:frames.length,frameP50:frames[Math.floor(frames.length*.5)]||null,frameP95:frames[Math.floor(frames.length*.95)]||null,scrollHeight:pane.scrollHeight,viewport:pane.clientHeight});};
    const step=now=>{if(done)return;if(previous)frames.push(now-previous);previous=now;pane.scrollTop=(.5-.5*Math.cos(count*.12))*(pane.scrollHeight-pane.clientHeight);if(++count<100)requestAnimationFrame(step);else finish();};
    requestAnimationFrame(step);setTimeout(finish,2000);
  })`);
  assert(measured.frames>=10,'CEF animation frames unavailable');
  await settings.evaluate("document.getElementById('cloudEnabled').click();document.getElementById('llmEnabled').click();document.querySelector('main.settings').scrollTop=0");
  const snapshot=await command('captions.snapshot'),visible=snapshot.items.filter(i=>!i.superseded);
  assert(visible.length>0,'run hybrid_host.mjs first');
  await delay(300);
  const text=await captions.evaluate("[...document.querySelectorAll('.words')].map(n=>n.textContent).join('')");assert.equal(text,visible.map(i=>i.text).join(''),'CEF visible words differ from native text');
  await captions.evaluate("document.querySelector('.source').click()");assert(await captions.evaluate("document.getElementById('versions').open&&document.getElementById('versionLocal').textContent.length>0"));
  await writeFile(resolve(out,'installed-sources.png'),Buffer.from((await captions.call('Page.captureScreenshot')).data,'base64'));
  await captions.evaluate("document.getElementById('closeVersions').click()");
  for(const [name,p] of [['captions',captions],['settings',settings]])await writeFile(resolve(out,'installed-'+name+'.png'),Buffer.from((await p.call('Page.captureScreenshot')).data,'base64'));
  const result={checks:['two interactive focusable overlay views','real CEF text input','independent optional service controls','native mouse-wheel scrolling','source dialog','visible text equals native complete text','services disabled and no test keys'],settings:measured,visibleText:text,views};
  await writeFile(resolve(out,'installed-ui.json'),JSON.stringify(result,null,2));console.log('PASS installed CEF UI',JSON.stringify(measured));
}finally{for(const s of sockets)s.close();host.close();}
