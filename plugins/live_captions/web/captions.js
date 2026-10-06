import {$,call,message,action,phases,time,refreshDropdowns} from './common.js';
import {segments,applyChanges,speakerKey,hue} from './transcript.mjs';
import {VirtualTranscript} from './virtual.mjs';
const items=new Map();let cursor=0,names={},config={},renameKey='',versionKey='',lastNames='',lastConfig='',lastChannels='',lastStatus='',lastSession,timer;
const pane=$('transcript');
const list=new VirtualTranscript(pane,render,holding=>{
  $('selectionStatus').hidden=!holding;$('selectionStatus').textContent=holding?'选区已固定 · 取消选择后同步修订':'';
  $('selectionStatus').classList.toggle('selection-status',holding);$('copy').textContent=holding?'复制选区':'复制';
  if(holding)$('follow').hidden=false;
});
const sourceNames={local:'本地',cloud:'云端','cloud-only':'云补',llm:'AI',mixed:'混合'};
let versionMembers=[];
const setText=(id,text)=>{const el=$(id);if(el.textContent!==text)el.textContent=text;};
const rows=()=>[...items.values()].filter(i=>!i.superseded&&(config.showPartial||(i.flags&1))).sort((a,b)=>a.startMs-b.startMs||a.key.localeCompare(b.key));
function name(item,speaker){return names[speakerKey(item,speaker)]||(speaker===0?'说话人待定':'说话人 '+speaker);}
function showVersions(key){
  const row=items.get(key);if(!row)return;
  const speakers=[...new Set(segments(row).map(part=>part.speaker))];
  $('versionSpeakers').replaceChildren(...speakers.map(speaker=>{
    const button=document.createElement('button'),identity=speakerKey(row,speaker);
    button.textContent=name(row,speaker);button.style.color=speaker>0?'hsl('+hue(identity)+' 63% 73%)':'';
    button.onclick=()=>{renameKey=identity;$('speakerName').value=names[identity]||'';$('rename').showModal();$('speakerName').focus();};return button;
  }));
  versionMembers=row.members?.length?row.members:[row];
  $('versionPart').replaceChildren(...versionMembers.map((m,i)=>{const o=document.createElement('option');o.value=String(i);o.textContent=(i+1)+' · '+(m.localText||m.text||'云端补充').slice(0,45);return o;}));
  $('versionPart').value='0';$('versionPartField').hidden=versionMembers.length<2;refreshDropdowns();showVersionPart();
  if(!$('versions').open)$('versions').showModal();
}
function showVersionPart(){
  const item=versionMembers[Number($('versionPart').value)||0];if(!item)return;versionKey=item.key;
  setText('versionLocal',item.localText||'（本地没有识别出文字）');setText('versionCloud',item.cloudText||'（没有云端候选）');setText('versionCurrent',item.text);
  setText('versionNotes',(item.disputed?'本地与云候选差异较大，可比较版本。\n':'')+(item.llmMode==='context'?'上下文纠错：允许模型推断，未以候选或热词作为硬性门槛。\n':'')+(item.displayChoice&&item.displayChoice!=='auto'?'已手动选择 '+(item.displayChoice==='local'?'本地':'云端')+' 版本。\n':'')+(item.llmSuggestions||[]).map(e=>(e.applied?'已应用：':'仅建议，未应用：')+e.before+' → '+e.after+' ['+({cloud:'云端候选',glossary:'会议热词',context:'上下文推断',uncertain:'不确定'}[e.evidence]||'模型推断')+']'+(e.reason?' · '+e.reason:'')).join('\n'));
  $('useLocal').disabled=!!item.cloudOnly;$('useCloud').disabled=!item.cloudText;
}
$('versionPart').onchange=showVersionPart;
async function rowAction(button,command,args){
  button.disabled=true;
  try{await call(command,args);list.releaseSelection();}catch(e){message(e.message,true);}finally{if(button.isConnected)button.disabled=false;}
}
function render(item,article=document.createElement('article')){
  article.className='utterance'+((item.flags&1)?'':' partial');article.dataset.key=item.key;article.replaceChildren();
  const meta=document.createElement('div');meta.className='meta';
  const device=document.createElement('span');device.className='device';device.textContent=item.device;meta.append(device);
  if(config.showTimestamps){const clock=document.createElement('span');clock.textContent=time(item.startMs);meta.append(clock);}
  if((item.flags&4)||(item.tokens||[]).some(t=>t.flags&4)){const overlap=document.createElement('span');overlap.className='overlap';overlap.textContent='多人同时说话';meta.append(overlap);}
  if(item.speakerBasis){const basis=document.createElement('span');basis.textContent=item.speakerBasis==='cloud-segment'?'云段归属':'云句归属';basis.title='使用云端定稿的时间边界，汇总本地说话人证据；身份仍由本地模型判断，不是云端声纹识别';meta.append(basis);}
  const source=document.createElement('button');source.className='source '+(item.disputed?'disputed':item.source||'local');source.textContent=(item.llmContextual?'AI·上下文':sourceNames[item.source]||'本地')+(item.disputed&&!item.llmContextual?' · 待确认':item.llmChecked&&item.source!=='llm'&&!item.llmContextual?' · AI 已核对':'');source.title='查看原文、候选和处理记录';source.onclick=()=>showVersions(item.key);meta.append(source);article.append(meta);
  const groups=[];for(const part of segments(item)){const last=groups.at(-1);if(last&&last.speaker===part.speaker)last.text+=part.text;else groups.push({...part});}
  const bubble=document.createElement('div');bubble.className='bubble';
  for(const part of groups){
    const run=document.createElement('span');run.className='speaker-run';const key=speakerKey(item,part.speaker);
    if(part.speaker>0){const color=hue(key);run.style.setProperty('--speaker','hsl('+color+' 63% 73%)');if(groups.length===1){bubble.style.setProperty('--speaker','hsl('+color+' 63% 73%)');bubble.style.backgroundColor='hsl('+color+' 28% 20%)';}}
    const text=document.createElement('span');text.className='words';text.textContent=part.text;run.append(text);bubble.append(run);
  }
  const actions=document.createElement('span');actions.className='row-actions';
  const join=document.createElement('button');join.className='join-next';join.textContent='并入下句';join.disabled=!item.nextKey;join.title=item.nextKey?'合并到本通道下一句；不删字、不改变说话人编号':'等待本通道下一句';join.setAttribute('aria-label','合并到本通道下一句');join.onclick=()=>rowAction(join,'captions.rows.merge',{key:item.key,next:item.nextKey});actions.append(join);
  if(item.mergeIds?.length){const split=document.createElement('button');split.className='split-row';split.textContent='撤销合并';split.title='撤销此行的手动合并，恢复云端句子或本地分行';split.onclick=()=>rowAction(split,'captions.rows.split',{key:item.key});actions.append(split);}
  bubble.append(actions);article.append(bubble);
  return article;
}
function update(snapshot){
  if(lastSession===snapshot.status.session&&snapshot.cursor<cursor)return ['loading','running','stopping'].includes(snapshot.status.phase);
  config=snapshot.config;names=snapshot.status.speakerNames;
  const sessionChanged=lastSession!==undefined&&lastSession!==snapshot.status.session;lastSession=snapshot.status.session;
  const display=JSON.stringify([config.fontSize,config.opacity,config.showPartial,config.showTimestamps,config.compact]),nameSignature=JSON.stringify(names);
  const force=snapshot.reset||display!==lastConfig||nameSignature!==lastNames;lastConfig=display;lastNames=nameSignature;
  applyChanges(items,snapshot);cursor=snapshot.cursor;
  // A full snapshot can also mean missed deltas, not a new/cleared meeting.
  if(snapshot.items.length||force)list.setRows(rows(),force,sessionChanged||(snapshot.reset&&!snapshot.items.length));
  if(force){document.body.classList.toggle('compact',config.compact??true);pane.style.setProperty('--text-size',(config.fontSize||16)+'px');document.documentElement.style.setProperty('--panel','rgba(15,22,36,'+config.opacity+')');}
  const s=snapshot.status,active=['running','loading','stopping'].includes(s.phase),statusKey=s.phase+config.saveTranscript+config.cloudAsr?.enabled+config.llm?.enabled;
  if(statusKey!==lastStatus){lastStatus=statusKey;$('start').disabled=active;$('stop').disabled=!active||s.phase==='stopping';$('clear').disabled=active;$('status').className='badge '+s.phase;$('status').lastElementChild.textContent=phases[s.phase]||s.phase;$('disableServices').hidden=!config.cloudAsr?.enabled&&!config.llm?.enabled;}
  setText('elapsed',time(s.elapsedMs));setText('count',list.rows.length+' 行'+(config.saveTranscript?' · 已启用保存':''));
  const channelSignature=JSON.stringify([config.cloudAsr?.enabled,config.llm?.enabled,s.streams.map(x=>[x.key,x.state,Math.round(x.queueMs/100),x.error,x.rejectedFrames]),s.enhancements]);
  if(channelSignature!==lastChannels){lastChannels=channelSignature;$('channels').replaceChildren(...s.streams.map(stream=>{const el=document.createElement('span');el.className='channel';el.textContent=stream.label+' · '+(stream.state>=3?'已结束':Math.round(stream.queueMs)+' ms 排队')+(stream.rejectedFrames?' · 音频溢出':'');el.title=stream.error||'平均推理 '+stream.computeMs.toFixed(1)+' ms';return el;}));
    const service=document.createElement('span');service.className='channel';const cloud=s.enhancements?.cloud||[],llm=s.enhancements?.llm;
    const llmTimedOut=llm?.state==='error'&&/\((12017|12002)\)/.test(llm.error||'');
    const llmError=llmTimedOut?'请求超过 '+(config.llm.timeoutMs/1000)+' 秒被取消；结束采集后到设置增大 LLM 超时':llm?.error;
    service.textContent=(config.cloudAsr?.enabled?'云 ASR '+(cloud.some(c=>c.state==='error'||c.state==='cancelled')?'异常，本地继续':cloud.length&&cloud.every(c=>c.state==='done')?'已完成':cloud.some(c=>c.state==='streaming')?'已连接':'等待/处理中'):'云 ASR 关闭')+' · '+(config.llm?.enabled?'LLM '+(llm?.pending?'处理 '+llm.pending+' 段':llmTimedOut?'超时 '+(config.llm.timeoutMs/1000)+' 秒':llm?.state==='error'?'异常，本地继续':'待命'):'LLM 关闭');service.title=[...cloud.map(c=>c.error),llmError].filter(Boolean).join('\n');$('channels').append(service);
    const errors=[...s.streams.map(x=>x.error),...cloud.map(c=>c.error),llmError].filter(Boolean);setText('serviceSummary',s.streams.length+' 通道 · '+(config.cloudAsr?.enabled?'云 ASR 开':'本地')+(config.llm?.enabled?' · LLM 开':'')+(llmTimedOut?' · LLM 超时':errors.length?' · 有异常':''));$('serviceSummary').title=errors.join('\n')||'展开查看设备、排队和云服务状态';$('serviceSummary').classList.toggle('warning',errors.length>0);
  }
  if(s.error)message(s.error,true);return active;
}
pane.addEventListener('wheel',e=>{if(e.deltaY<0){list.follow=false;$('follow').hidden=false;}},{passive:true});
pane.addEventListener('scroll',()=>{const near=pane.scrollHeight-pane.scrollTop-pane.clientHeight<55;list.follow=near&&!list.holding;$('follow').hidden=list.follow;},{passive:true});
action('follow',async()=>{list.releaseSelection();list.follow=true;list.schedule();$('follow').hidden=true;});
action('settings',()=>call('captions.settings.open'));action('hide',()=>call('captions.hide'));
action('start',async()=>{message('');await call('captions.start');});action('stop',()=>call('captions.stop'));
action('disableServices',async()=>{await call('captions.services.disable',{service:'all'});message('云端 ASR 和 LLM 已关闭，本地识别继续');});
action('clear',async()=>{await call('captions.clear');list.releaseSelection();cursor=0;});
action('export',async()=>{const r=await call('captions.export',{format:$('format').value});message('已导出 '+r.utterances+' 段：'+r.path);});
action('copy',async()=>{const selected=list.selectedText();await navigator.clipboard.writeText(selected||rows().map(i=>'['+time(i.startMs)+'] '+i.device+': '+i.text).join('\n'));message(selected?'已复制选中的文字':'已复制当前字幕（包含滚动区域外的历史）');});
$('cancelRename').onclick=()=>$('rename').close();$('closeVersions').onclick=()=>$('versions').close();
for(const [button,source] of [['useLocal','local'],['useCloud','cloud'],['useAuto','auto']])action(button,async()=>{await call('captions.revision.select',{key:versionKey,source});$('versions').close();});
$('renameForm').onsubmit=async event=>{event.preventDefault();try{await call('captions.speaker.rename',{key:renameKey,name:$('speakerName').value.trim()});$('rename').close();}catch(e){message(e.message,true);}};
async function poll(){let active=false;try{active=update(await call('captions.snapshot',{after:cursor}));}catch(e){message(e.message,true);}finally{timer=setTimeout(poll,document.hidden?2500:active?160:1000);}}
document.addEventListener('visibilitychange',()=>{if(!document.hidden){clearTimeout(timer);poll();}});
window.addEventListener('pagehide',()=>{clearTimeout(timer);list.destroy();});
poll();
