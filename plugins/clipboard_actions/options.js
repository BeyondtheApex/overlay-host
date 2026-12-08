import {questionSteps} from './presets.mjs';
const $=id=>document.getElementById(id),call=(name,args={})=>window.overlayHostBridge.request(name,args);
let initial,operation,answer,poll;
const report=e=>$('status').textContent=e.message??String(e);
const run=fn=>async()=>{try{await fn();}catch(e){report(e);}};
function fill(c){for(const key of ['title','prompt','sessionId','maxImageDimension','screenTarget'])$(key).value=c[key];document.querySelector(`input[name=mode][value=${c.sessionMode}]`).checked=true;$('tools').value=c.tools.join('\n');$('delivery').value=JSON.stringify(c.delivery,null,2);}
function showChains(bindings){$('chains').textContent=JSON.stringify(bindings,null,2);}
async function save(){const saved=await call('clipboard-actions.config.set',{title:$('title').value,prompt:$('prompt').value,sessionMode:document.querySelector('input[name=mode]:checked').value,sessionId:$('sessionId').value,tools:$('tools').value.split('\n').map(s=>s.trim()).filter(Boolean),maxImageDimension:Number($('maxImageDimension').value),screenTarget:$('screenTarget').value,delivery:JSON.parse($('delivery').value)});showChains(saved.bindings);report('已保存');return saved.config;}
async function track(){
  clearTimeout(poll);
  // Keyboard runs are ordinary host operations, not private plugin state.
  const latest=(await call('overlay.operation.list')).filter(o=>['clipboard-actions.ask-latest','clipboard-actions.ask-screen','clipboard-actions.ask-window'].includes(o.name)).sort((a,b)=>b.id-a.id)[0];
  if(latest&&(!operation||latest.id>operation)){operation=latest.id;answer=null;}
  if(!operation)throw Error('尚无可查询的快捷键或页面请求');
  const op=await call('overlay.operation.query',{id:operation});
  if(['pending','running'].includes(op.state)){report('正在执行命令链');poll=setTimeout(()=>void track().catch(report),1000);return;}
  if(op.state!=='succeeded')throw Error(op.error||'命令链执行失败或已取消');
  answer??=JSON.parse(op.result).results.answer;
  const {turn}=await call('acp.turn.status',{sessionId:answer.sessionId});
  report([turn?.status,turn?.deliveryStatus,turn?.error,turn?.deliveryError].filter(Boolean).join(' · ')||'请求已提交');
  if(turn){answer.turnId=turn.id;if(turn.status==='running'||turn.deliveryStatus==='running')poll=setTimeout(()=>void track().catch(report),1000);}
}
async function ask(source,input={}){const config=await save();const started=await call('overlay.command.sequence.run',{steps:questionSteps(config,source,input)});operation=started.operation;answer=null;await track();}
$('save').onclick=run(save);$('ask').onclick=run(()=>ask('latest'));$('ask-item').onclick=run(()=>ask('item',{id:Number($('item').value)}));$('ask-screen').onclick=run(()=>ask('screen'));
$('restore').onclick=()=>{$('prompt').value=initial.defaultPrompt;$('delivery').value=JSON.stringify(initial.defaultDelivery,null,2);report('已恢复编辑内容，请保存');};
$('refresh').onclick=run(track);
$('cancel').onclick=run(async()=>{await track();if(answer)await call('acp.session.cancel',{sessionId:answer.sessionId,expectedTurnId:answer.turnId});else await call('overlay.operation.cancel',{id:operation});await track();});
for(const [button,command] of [['retry','acp.turn.retry'],['redeliver','acp.delivery.retry']])$(button).onclick=run(async()=>{await track();if(!answer)throw Error('尚未提交 ACP 请求');await call(command,{sessionId:answer.sessionId,expectedTurnId:answer.turnId});await track();});
try{initial=await call('clipboard-actions.config.get');fill(initial.config);showChains(initial.bindings);}catch(e){report(e);}
