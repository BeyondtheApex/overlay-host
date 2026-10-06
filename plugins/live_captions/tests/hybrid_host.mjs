import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {readFile,writeFile,mkdir} from 'node:fs/promises';
import {resolve} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {HostClient} from '../../mcp_gateway/host-client.mjs';
const root=resolve(import.meta.dirname,'..'),out=resolve(root,'results/hybrid-host');await mkdir(out,{recursive:true});
const client=new HostClient(43127,10000);await client.connect();
async function command(name,args={}){const r=await client.request(name,args);if(r.code)throw Error(name+': '+r.error);return JSON.parse(r.result||'null');}
const original=await command('captions.config.get');assert(!original.cloudAsr.apiKeySet&&!original.llm.apiKeySet,'Use an isolated fixture when real service keys are configured');assert(!['loading','running','stopping'].includes((await command('captions.status')).phase));
await writeFile(resolve(out,'config-before.json'),JSON.stringify(original,null,2));
const server=spawn('C:/ProgramData/miniconda3/python.exe',[resolve(root,'tests/mock_services.py'),'--port','0'],{stdio:['ignore','pipe','pipe'],windowsHide:true});
const port=await new Promise((r,j)=>{server.stdout.once('data',b=>r(Number(b.toString().trim().split(' ')[1])));server.once('error',j);});
const cloud={...original.cloudAsr,protocol:'dashscope',endpoint:'ws://127.0.0.1:'+port+'/ws',model:'host-fixture',apiKey:'test-key',timeoutMs:2000};
const llm={...original.llm,endpoint:'http://127.0.0.1:'+port+'/llm',model:'host-fixture',apiKey:'test-key',timeoutMs:2000};
const audio='C:/Users/kaiwe/Documents/Codex/2026-10-04/new-chat/research/audio/chinese-public.wav';
const results=[];
try{
  for(const [name,a,l,fail,disable] of [['local',false,false,false,false],['cloud',true,false,false,false],['llm',false,true,false,false],['both',true,true,false,false],['failure-fallback',true,true,true,false],['disable-live',true,true,false,true]]){
    await command('captions.config.set',{config:{cloudAsr:{...cloud,enabled:a,endpoint:fail?'ws://127.0.0.1:'+port+'/missing':cloud.endpoint},llm:{...llm,enabled:l,endpoint:fail?'http://127.0.0.1:'+port+'/fail':llm.endpoint},saveTranscript:false}});
    await command('captions.replay',{files:[audio]});let disabled=false,seenLocal=false;const started=Date.now();let snapshot;
    do{
      await delay(150);snapshot=await command('captions.snapshot');
      assert.notEqual(snapshot.status.phase,'error',snapshot.status.error);
      seenLocal ||= snapshot.items.some(i=>i.localText);
      if(disable&&!disabled&&snapshot.status.phase==='running'){await command('captions.services.disable',{service:'all'});disabled=true;}
      if(Date.now()-started>25000)throw Error(name+' timed out');
    }while(snapshot.status.phase!=='stopped');
    assert(seenLocal,name+' lost local fallback');assert(snapshot.status.streams.every(s=>s.receivedFrames===s.processedFrames&&s.rejectedFrames===0));
    const visible=snapshot.items.filter(i=>!i.superseded);assert(visible.length>0);assert(visible.some(i=>(i.localText||'').includes('语音识别模型')));
    if(a&&!fail&&!disable){assert(visible.some(i=>i.cloudText),'cloud candidate missing');assert.equal(visible.length,1,'late timestamps must not duplicate cloud words');assert.equal(visible.filter(i=>i.cloudOnly).length,0,'local phrase already covers this fixture');}
    if(l&&!fail&&!disable)assert(visible.some(i=>i.llmChecked),'LLM result missing');
    if(fail)assert(snapshot.status.enhancements.cloud.some(s=>s.state==='error')||snapshot.status.enhancements.llm.state==='error');
    if(disable){const c=await command('captions.config.get');assert(!c.cloudAsr.enabled&&!c.llm.enabled);}
    if(name==='both'){
      const item=visible.find(i=>i.cloudText&&!i.cloudOnly);assert(item);
      await command('captions.revision.select',{key:item.key,source:'local'});let selected=(await command('captions.snapshot')).items.find(i=>i.key===item.key);assert.equal(selected.text,selected.localText);
      assert(!selected.llmChecked&&!selected.beforeLlm&&!selected.llmSuggestions,'reverting must clear labels belonging to an older AI version');
      await command('captions.revision.select',{key:item.key,source:'cloud'});selected=(await command('captions.snapshot')).items.find(i=>i.key===item.key);assert.equal(selected.text,selected.cloudText);
      const file=await command('captions.export',{format:'json'});const exported=JSON.parse(await readFile(file.path,'utf8'));assert(exported.utterances.every(i=>!i.superseded));
    }
    const summary={name,durationMs:Date.now()-started,visible:visible.length,sources:visible.map(i=>i.source),llmChecked:visible.filter(i=>i.llmChecked).length,streams:snapshot.status.streams,enhancements:snapshot.status.enhancements};results.push(summary);
    await writeFile(resolve(out,name+'.json'),JSON.stringify(snapshot,null,2));console.log('PASS',name,summary.durationMs+'ms',JSON.stringify(summary.sources));
  }
  // Exercise the exact native unload/reload path that exposed a loader lifetime bug.
  for(let cycle=1;cycle<=3;cycle++){
    await command('overlay.package.disable',{id:'live-captions'});
    await command('overlay.package.enable',{id:'live-captions'});
    await command('captions.replay',{files:[audio]});const began=Date.now();let final;
    do{await delay(150);final=await command('captions.snapshot');assert.notEqual(final.status.phase,'error',final.status.error);assert(Date.now()-began<25000,'reload playback timed out');}while(final.status.phase!=='stopped');
    assert(final.items.some(i=>(i.localText||'').includes('语音识别模型')));assert(final.status.streams.every(s=>s.processedFrames===s.receivedFrames&&s.rejectedFrames===0));
    results.push({name:'reload-'+cycle,durationMs:Date.now()-began,streams:final.status.streams});console.log('PASS native reload',cycle);
  }
  await writeFile(resolve(out,'PASS.json'),JSON.stringify(results,null,2));
}finally{
  try{const s=await command('captions.status');if(['running','loading'].includes(s.phase)){await command('captions.stop');for(let n=0;n<100;n++){if((await command('captions.status')).phase==='stopped')break;await delay(100);}}
    await command('captions.config.set',{config:{...original,cloudAsr:{...original.cloudAsr,clearKey:true},llm:{...original.llm,clearKey:true}}});
  }catch(e){console.error('RESTORE FAILED',e.message);process.exitCode=1;}
  server.kill();client.close();
}
