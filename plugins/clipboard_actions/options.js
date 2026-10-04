const $=id=>document.getElementById(id),call=(name,args={})=>window.overlayHostBridge.request(name,args);
let initial;
const report=e=>$('status').textContent=e.message??String(e);
const run=fn=>async()=>{try{await fn();}catch(e){report(e);}};
function fill(c){for(const key of ['title','prompt','sessionId','maxImageDimension'])$(key).value=c[key];document.querySelector(`input[name=mode][value=${c.sessionMode}]`).checked=true;$('tools').value=c.tools.join('\n');$('delivery').value=JSON.stringify(c.delivery,null,2);}
async function save(){await call('clipboard-actions.config.set',{title:$('title').value,prompt:$('prompt').value,sessionMode:document.querySelector('input[name=mode]:checked').value,sessionId:$('sessionId').value,tools:$('tools').value.split('\n').map(s=>s.trim()).filter(Boolean),maxImageDimension:Number($('maxImageDimension').value),delivery:JSON.parse($('delivery').value)});report('已保存');}
let poll;
async function track(){const state=await call('clipboard-actions.status');report(state.error||[state.turn?.status,state.turn?.deliveryStatus,state.turn?.deliveryError].filter(Boolean).join(' · '));if(state.turn?.status==='running'||state.turn?.deliveryStatus==='running')poll=setTimeout(()=>void track().catch(report),1000);}
$('save').onclick=run(save);$('ask').onclick=run(async()=>{await save();await call('clipboard-actions.ask.latest');clearTimeout(poll);await track();});$('ask-item').onclick=run(async()=>{await save();await call('clipboard-actions.ask.item',{id:Number($('item').value)});clearTimeout(poll);await track();});
$('restore').onclick=()=>{$('prompt').value=initial.defaultPrompt;$('delivery').value=JSON.stringify(initial.defaultDelivery,null,2);report('已恢复编辑内容，请保存');};
$('refresh').onclick=run(track);
for(const [button,command] of [['cancel','acp.session.cancel'],['retry','acp.turn.retry'],['redeliver','acp.delivery.retry']])$(button).onclick=run(async()=>{const state=await call('clipboard-actions.status');if(!state.sessionId||!state.turn)throw Error('本次启动后尚未提交请求');await call(command,{sessionId:state.sessionId,expectedTurnId:state.turn.id});clearTimeout(poll);await track();});
try{initial=await call('clipboard-actions.config.get');fill(initial.config);}catch(e){report(e);}
