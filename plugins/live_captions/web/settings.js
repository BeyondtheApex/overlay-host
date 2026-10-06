import {$,call,message,action,phases,refreshDropdowns} from './common.js';
const numeric=['gpu','cpuThreads','endpointMs','diarChunk','boost','fontSize','opacity','historyLimit'];
const checks=['diarization','saveTranscript','showPartial','showTimestamps','topmost','compact'];
const strings=['asrModel','diarModel','hotwords'];
let config,deviceList=[],lastState='';
function selected(){return [...$('devices').querySelectorAll('.device-row')].filter(row=>row.querySelector('input[type=checkbox]').checked).map(row=>{
  const d=deviceList[Number(row.dataset.index)];return {id:d.id,kind:d.kind,label:row.querySelector('input[type=text]').value.trim()||d.label};
});}
async function devices(preserve=true){
  const chosen=preserve?selected():config.devices;
  deviceList=await call('captions.devices');
  for(const saved of chosen)if(!deviceList.some(d=>d.id===saved.id&&d.kind===saved.kind))deviceList.push({...saved,missing:true});
  $('devices').replaceChildren(...deviceList.map((d,index)=>{
    const saved=chosen.find(s=>s.id===d.id&&s.kind===d.kind),row=document.createElement('div');row.className='device-row';row.dataset.index=index;
    const check=document.createElement('input');check.type='checkbox';check.checked=!!saved;check.setAttribute('aria-label','选择 '+d.label);row.classList.toggle('selected',check.checked);check.onchange=()=>row.classList.toggle('selected',check.checked);
    const info=document.createElement('div');info.className='grow';
    const kind=document.createElement('div');kind.className='device-kind';kind.textContent=(d.kind===1?'麦克风 / 输入':'扬声器 / 回环')+(d.isDefault?' · 系统默认':'')+(d.missing?' · 当前不可用':'');
    const name=document.createElement('div');name.className='device-name';name.textContent=d.label;
    const label=document.createElement('input');label.type='text';label.value=saved?.label||d.label;label.maxLength=100;label.setAttribute('aria-label','通道显示名称');label.title='通道显示名称';
    info.append(kind,name,label);row.append(check,info);return row;
  }));
}
function collect(){
  const next={devices:selected()};
  for(const key of numeric)next[key]=Number($(key).value);
  for(const key of checks)next[key]=$(key).checked;
  for(const key of strings)next[key]=$(key).value.trim();
  next.language=$('language').value==='custom'?$('languageCode').value.trim():$('language').value;
  next.cloudAsr={enabled:$('cloudEnabled').checked,protocol:$('cloudProtocol').value,endpoint:$('cloudEndpoint').value.trim(),model:$('cloudModel').value.trim(),apiKey:$('cloudKey').value,clearKey:$('cloudClearKey').checked,timeoutMs:Number($('cloudTimeout').value),chunkSeconds:Number($('cloudChunk').value),language:$('cloudLanguage').value.trim()};
  next.llm={enabled:$('llmEnabled').checked,endpoint:$('llmEndpoint').value.trim(),model:$('llmModel').value.trim(),apiKey:$('llmKey').value,clearKey:$('llmClearKey').checked,timeoutMs:Number($('llmTimeout').value),mode:$('llmMode').value,maxTokens:Number($('llmTokens').value)};
  next.cloudAsr.semanticPunctuation=$('cloudSemantic').checked;next.cloudAsr.sentenceSpeakers=$('cloudSentenceSpeakers').checked;
  next.llm.contextTurns=Number($('llmContextTurns').value);next.llm.contextSeconds=Number($('llmContextSeconds').value);next.llm.contextChars=Number($('llmContextChars').value);
  return next;
}
async function save(start){
  if(!$('fields').reportValidity())return;
  config=await call('captions.config.set',{config:collect()});fillServices();message('配置已保存');
  if(start){await call('captions.start');await call('captions.show');}
}
action('close',()=>call('captions.settings.close'));action('refresh',()=>devices());
action('save',()=>save(false));action('saveStart',()=>save(true));action('stop',()=>call('captions.stop'));
$('language').onchange=()=>{$('languageCode').hidden=$('language').value!=='custom';};
function serviceVisibility(){
  $('cloudFields').hidden=!$('cloudEnabled').checked;$('llmFields').hidden=!$('llmEnabled').checked;
  const upload=$('cloudProtocol').value==='transcriptions';$('chunkField').hidden=!upload;
  $('semanticField').hidden=upload;
  $('cloudEndpoint').placeholder=upload?'https://你的服务/v1/audio/transcriptions':'wss://dashscope.aliyuncs.com/api-ws/v1/inference';
  $('cloudModel').placeholder=upload?'whisper-1 或兼容模型':'fun-asr-realtime';
  $('cloudHelp').textContent=upload?'HTTP 按固定时长上传 WAV，云端修订会有分块延迟。模型须支持 verbose_json 和 word 时间戳；启用按句归属时还请求 segment 时间戳。未返回分段则保留逐词对齐。':'实时协议连续发送 PCM 16 kHz。Fun-ASR 支持语义断句；其他兼容模型若不接受该参数，可关闭语义断句，继续使用服务定稿边界。';
  for(const id of ['cloudEndpoint','cloudModel'])$(id).required=$('cloudEnabled').checked;
  for(const id of ['llmEndpoint','llmModel'])$(id).required=$('llmEnabled').checked;
}
function fillServices(){
  const a=config.cloudAsr,l=config.llm;
  $('llmContextTurns').value=l.contextTurns??12;$('llmContextSeconds').value=l.contextSeconds??120;$('llmContextChars').value=l.contextChars??6000;
  $('cloudSemantic').checked=a.semanticPunctuation??true;$('cloudSentenceSpeakers').checked=a.sentenceSpeakers??true;
  $('cloudEnabled').checked=a.enabled;$('cloudProtocol').value=a.protocol;$('cloudEndpoint').value=a.endpoint;$('cloudModel').value=a.model;$('cloudLanguage').value=a.language;$('cloudTimeout').value=a.timeoutMs;$('cloudChunk').value=a.chunkSeconds;
  $('llmEnabled').checked=l.enabled;$('llmEndpoint').value=l.endpoint;$('llmModel').value=l.model;$('llmTimeout').value=l.timeoutMs;$('llmMode').value=l.mode??'context';$('llmTokens').value=l.maxTokens;
  for(const [prefix,c] of [['cloud',a],['llm',l]]){$(prefix+'Key').value='';$(prefix+'ClearKey').checked=false;$(prefix+'KeyState').textContent=c.apiKeySet?'密钥已加密保存；留空不修改':'未保存密钥';}
  serviceVisibility();refreshDropdowns();
}
for(const id of ['cloudEnabled','llmEnabled','cloudProtocol'])$(id).onchange=serviceVisibility;
for(const [id,service] of [['disableCloud','asr'],['disableLlm','llm']])action(id,async()=>{config=await call('captions.services.disable',{service});fillServices();message('可选服务已关闭，本地识别继续');});
async function status(){
  try{const s=await call('captions.status');const active=['loading','running','stopping'].includes(s.phase);
    if(s.services&&(config.cloudAsr.enabled!==s.services.asr||config.llm.enabled!==s.services.llm)){config.cloudAsr.enabled=s.services.asr;config.llm.enabled=s.services.llm;$('cloudEnabled').checked=s.services.asr;$('llmEnabled').checked=s.services.llm;serviceVisibility();}
    const signature=s.phase+config.cloudAsr.enabled+config.llm.enabled;if(signature!==lastState){lastState=signature;$('fields').disabled=active;$('save').disabled=active;$('saveStart').disabled=active;$('stop').hidden=!active;$('disableCloud').hidden=!config.cloudAsr.enabled;$('disableLlm').hidden=!config.llm.enabled;$('state').textContent=(phases[s.phase]||s.phase)+(active?' · 可立即关闭云服务；其他设置停止后修改':' · 配置保存在本机');}
    if(s.error)message(s.error,true);
  }catch(e){message(e.message,true);}finally{setTimeout(status,1500);}
}
async function init(){try{
  config=await call('captions.config.get');
  for(const key of [...numeric,...strings])$(key).value=config[key];
  for(const key of checks)$(key).checked=config[key]??(key==='compact');
  if([...$('language').options].some(o=>o.value===config.language))$('language').value=config.language;
  else{$('language').value='custom';$('languageCode').value=config.language;$('languageCode').hidden=false;}
  fillServices();await devices(false);status();
}catch(e){message(e.message,true);setTimeout(init,1000);}}
init();
