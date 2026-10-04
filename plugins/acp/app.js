import DOMPurify from './sanitize.js';
import {appendBlocks,blockSource,visibleRange} from './blocks.mjs';
import {SettingsPanel,el} from './settings.js';
import {choice,closeChoice} from './choice.js';
import {turnView} from './turn-view.mjs';
const $=id=>document.getElementById(id);
const viewport=$('messages'), list=$('message-list'), top=$('top-space'), bottom=$('bottom-space');
const worker=new Worker('./markdown-worker.js',{type:'module'});
let state={}, active=null, blocks=[], offsets=[0], historyStart=0, loading=false, generation=0, frame=0, following=true;
let deferred=[];
let programmaticTop=null;
const scrollTo=position=>{viewport.scrollTop=position;programmaticTop=viewport.scrollTop;};
const messages=new Map(), nodes=new Map(), heights=new Map(), pending=new Map();
const call=(name,args={})=>window.overlay.host.call(name,args);
const error=reason=>{$('error').hidden=false;$('error').querySelector('span').textContent=reason?.message || String(reason);};
const run=promise=>promise.catch(error);
const settings=new SettingsPanel(call,error),expandedThoughts=new Set(),drafts=new Map();let attachments=[],sessionSignature='',permissionSignature='',planSignature='',slashSignature='';
const slash=choice([],'','/ 指令');slash.id='slash';slash.setAttribute('aria-label','Agent 斜杠指令');$('slash').replaceWith(slash);
const expandedTurns=new Map(),messageCache=new Map();let turnSignature='',lastTurn;
const schedule=()=>{if(!frame)frame=requestAnimationFrame(()=>{frame=0;renderWindow();});};
function measureOffsets(){offsets=[0];for(const block of blocks)offsets.push(offsets.at(-1)+(heights.get(block.id) ?? (block.summary?28:Math.max(35,Math.ceil(block.text.length/85)*22))));}
const observer=new ResizeObserver(entries=>{
  let changed=false,adjust=0;
  for(const entry of entries){const id=entry.target.dataset.id;const value=entry.borderBoxSize?.[0]?.blockSize ?? entry.contentRect.height;const previous=heights.get(id);if(value>0 && value!==previous){if(entry.target.offsetTop<viewport.scrollTop)adjust+=value-(previous ?? value);heights.set(id,value);changed=true;}}
  if(changed){measureOffsets();if(!following && adjust)scrollTo(viewport.scrollTop+adjust);schedule();}
});
function rebuild(){
  const old=new Map(blocks.map(block=>[block.id,block]));blocks=[];
  const session=state.session ?? state.sessions?.find(item=>item.id===active);
  for(const item of turnView([...messages.values()],session?.turn,expandedTurns)){
    if(item.summary){blocks.push({id:'turn:'+item.id,messageId:null,turnId:item.id,role:'activity',summary:true,text:item.text,version:0,open:item.open});continue;}
    const message=item.message,key=[message.content.length,message.toolSummary?.revision,expandedThoughts.has(message.id),item.process].join(':');let cached=messageCache.get(message.id);
    if(!cached || cached.key!==key || cached.content!==message.content){cached={key,content:message.content,blocks:messageBlocks(message)};messageCache.set(message.id,cached);}
    for(const block of cached.blocks){block.process=Boolean(item.process);blocks.push(block);}
  }
  blocks=blocks.map(block=>{const previous=old.get(block.id);if(previous && blockSource(previous)===blockSource(block)){previous.process=block.process;previous.open=block.open;return previous;}
    if(previous)block.version=previous.version+1;return block;});
  measureOffsets();schedule();
}
function messageBlocks(message){
  if(message.role==='tool'){const status=message.toolSummary?.status;const title=message.content.replace(/\s*·\s*(pending|in_progress|completed|failed)$/,'');return [{id:message.id+':summary',messageId:message.id,role:'tool',text:`${status==='failed'?'!':'⌘'} ${title}`,version:message.toolSummary?.revision ?? message.content.length,summary:true}];}
  const result=[];
  if(message.role==='thought'){
    result.push({id:message.id+':summary',messageId:message.id,role:'thought',text:`${expandedThoughts.has(message.id)?'⌄':'›'} 思考`,version:message.content.length+(expandedThoughts.has(message.id)?1:0),summary:true,sealed:true});
    if(!expandedThoughts.has(message.id))return result;
  }
  appendBlocks(result,message.content,message.role,message.id);return result;
}
function replaceMessage(message){
  messageCache.delete(message.id);
  rebuild();return;

}
function renderWindow(){
  // Choose the new tail from logical heights before touching DOM. Scrolling
  // before updating spacers clamps to the old scrollHeight; that stale scroll
  // event used to switch off following during large streamed appends.
  const targetTop=following?Math.max(0,offsets.at(-1)-viewport.clientHeight):viewport.scrollTop;
  const [start,end]=visibleRange(offsets,targetTop,viewport.clientHeight);
  const wanted=new Set(blocks.slice(start,end).map(block=>block.id));
  for(const [id,node] of nodes)if(!wanted.has(id)){observer.unobserve(node);node.remove();nodes.delete(id);}
  top.style.height=offsets[start]+'px';bottom.style.height=Math.max(0,offsets.at(-1)-offsets[end])+'px';
  let previous=top;
  for(let i=start;i<end;i++){
    const block=blocks[i];let node=nodes.get(block.id);
    if(!node){node=document.createElement('article');node.className='block '+block.role;node.dataset.id=block.id;nodes.set(block.id,node);observer.observe(node);}
    node.className='block '+block.role+(block.summary?' summary':'')+(block.process?' process':'');
    if(previous.nextSibling!==node)list.insertBefore(node,previous.nextSibling);previous=node;
    if(node.dataset.version!==String(block.version)){
      node.dataset.version=String(block.version);
      if(block.summary){
        let button=node.querySelector('button');if(!button){button=el('button');node.replaceChildren(button);}
        button.textContent=block.text;button.title=block.text;button.className=block.role==='activity'?'activity-button':block.role==='tool'?'tool-button':'thought-button';
        if(block.role==='activity' || block.role==='thought')button.setAttribute('aria-expanded',String(block.role==='activity'?block.open:expandedThoughts.has(block.messageId)));
        button.onclick=()=>{if(block.role==='activity'){expandedTurns.set(block.turnId,!block.open);following=false;rebuild();}else if(block.role==='tool')run(settings.showTool(active,block.messageId));else {if(expandedThoughts.has(block.messageId))expandedThoughts.delete(block.messageId);else expandedThoughts.add(block.messageId);following=false;replaceMessage(messages.get(block.messageId));}};
      }else if(block.htmlVersion===block.version)node.innerHTML=block.html;
      else if(['assistant','thought'].includes(block.role)){
        const key=block.id+':'+block.version;
        if(!pending.has(key)){pending.set(key,true);worker.postMessage({id:block.id,version:block.version,generation,source:blockSource(block)});}
        if(!node.hasChildNodes())node.textContent=block.text;
      }else node.textContent=block.text;
    }
  }
  if(following)scrollTo(viewport.scrollHeight);
}
worker.onmessage=({data})=>{
  pending.delete(data.id+':'+data.version);
  if(data.generation!==generation)return;
  const block=blocks.find(block=>block.id===data.id);
  if(!block || block.version!==data.version)return;
  if(data.error)return error(data.error);
  block.html=DOMPurify.sanitize(data.html,{USE_PROFILES:{html:true},FORBID_TAGS:['img','video','audio','iframe','style','form','input','button'],FORBID_ATTR:['style']});block.htmlVersion=block.version;
  const node=nodes.get(block.id);if(node)node.innerHTML=block.html;
};
worker.onerror=error;
async function loadHistory(before,prepend=false){
  if(loading || !active)return;
  loading=true;const sessionId=active,token=generation,oldHeight=offsets.at(-1),oldTop=viewport.scrollTop;
  try{
    const result=await call('acp.session.history',{sessionId,limit:50,...(before!==undefined?{before}:{})});
    if(token!==generation)return;
    historyStart=result.start;
    if(prepend){const existing=[...messages.values()];messages.clear();for(const message of result.messages)messages.set(message.id,message);for(const message of existing)messages.set(message.id,message);}
    else {for(const message of result.messages)messages.set(message.id,message);}
    rebuild();
    $('empty-state').hidden=messages.size>0;
    if(prepend){following=false;viewport.scrollTop=oldTop+offsets.at(-1)-oldHeight;}
    $('older').hidden=historyStart===0;
  }finally{if(token===generation){loading=false;const patches=deferred;deferred=[];for(const payload of patches)applyDelta(payload);}}
}
function select(id){
  closeChoice();
  if(active)drafts.set(active,{text:$('input').value,attachments});
  const draft=drafts.get(id);$('input').value=draft?.text ?? '';attachments=draft?.attachments ?? [];renderAttachments();
  generation++;active=id;loading=false;deferred=[];following=true;messages.clear();messageCache.clear();expandedTurns.clear();expandedThoughts.clear();blocks=[];heights.clear();pending.clear();turnSignature='';lastTurn=null;
  for(const node of nodes.values()){observer.unobserve(node);node.remove();}nodes.clear();offsets=[0];
  if(id)run(loadHistory());else schedule();
}
function renderState(){
  const session=state.session ?? state.sessions?.find(s=>s.id===state.current),busy=session?.status==='running';
  $('session-title').textContent=session?.title || '新会话';
  const connectionLabel=({connecting:'连接中',connected:'Agent 已连接',ready:'已就绪',error:'连接失败',disconnected:'未连接'})[session?.connection] || '未连接';
  $('status').textContent=busy?'正在处理…':(session?.busy?'正在更新…':connectionLabel);
  $('cwd-label').textContent=session?.cwd || '';$('cwd-label').title=session?.cwd || '';
  $('cancel').hidden=!busy;$('send').disabled=busy || Boolean(session?.busy) || attachments.some(item=>item.loading);
  $('steer').hidden=!(busy && session?.agent?._meta?.steering?.supported);
  $('connect').textContent=session?.connection==='ready'?'已连接':'连接 Agent';$('connect').disabled=busy || Boolean(session?.busy) || session?.connection==='ready';
  $('empty-state').hidden=Boolean(session?.messageCount || messages.size);
  const waiting=new Set((state.permissions ?? []).map(item=>item.sessionId));$('sidebar-toggle').textContent=waiting.size?'☰ '+waiting.size:'☰';$('sidebar-toggle').title=waiting.size?`${waiting.size} 个会话等待权限确认`:'会话列表';
  const sig=JSON.stringify([state.current,(state.sessions ?? []).map(s=>[s.id,s.title,s.status,waiting.has(s.id)])]);
  if(sig!==sessionSignature){sessionSignature=sig;$('sessions').replaceChildren();
    for(const s of state.sessions ?? []){const button=el('button',s.title+(waiting.has(s.id)?' · 等待确认':s.status==='running'?' ···':''),'session'+(s.id===state.current?' current':''));button.title=s.title;button.onclick=()=>run(call('acp.session.current.set',{sessionId:s.id}).then(()=>{if(innerWidth<620)toggleSidebar(false);}));$('sessions').append(button);}}
  const requests=(state.permissions ?? []).filter(item=>item.sessionId===state.current),permSig=JSON.stringify(requests);
  if(permSig!==permissionSignature){permissionSignature=permSig;$('permissions').replaceChildren();
  for(const item of requests){
    const box=el('div',undefined,'permission'),label=el('strong',item.params.toolCall?.title || 'Agent 请求权限');box.append(label);
    box.append(el('p',session?.agent?.agentInfo?.title || session?.agent?.agentInfo?.name || '当前 Agent'));
    if(item.params.toolCall?.rawInput!==undefined)box.append(el('pre',JSON.stringify(item.params.toolCall.rawInput,null,2).slice(0,8000)));
    if(item.params.toolCall?.locations?.length)box.append(el('p',item.params.toolCall.locations.map(item=>item.path).join('\n')));
    for(const option of item.params.options ?? []){const button=document.createElement('button');button.textContent=option.name;button.onclick=()=>run(call('acp.permission.respond',{requestId:item.id,optionId:option.optionId}));box.append(button);}
    const cancel=document.createElement('button');cancel.textContent='拒绝';cancel.onclick=()=>run(call('acp.permission.respond',{requestId:item.id,outcome:'cancelled'}));box.append(cancel);$('permissions').append(box);
  }}
  const plan=session?.plan ?? [],planSig=JSON.stringify(plan);if(planSig!==planSignature){planSignature=planSig;$('plan').hidden=!plan.length;$('plan-summary').textContent=`任务计划 · ${plan.filter(item=>item.status==='completed').length}/${plan.length}`;$('plan-items').replaceChildren(...plan.map(item=>el('li',`${item.status==='completed'?'✓':item.status==='in_progress'?'→':'○'} ${item.content}`,item.status)));}
  const usage=session?.usage;$('usage').textContent=usage?`${Number(usage.used ?? 0).toLocaleString()} / ${Number(usage.size ?? 0).toLocaleString()}${usage.cost?` · ${usage.cost.amount} ${usage.cost.currency}`:''}`:'';$('usage').title='Agent 上报的上下文用量 / 容量与成本';
  const commands=session?.availableCommands ?? [],slashSig=JSON.stringify(commands);if(slashSig!==slashSignature){slashSignature=slashSig;slash.setOptions(commands.map(cmd=>({value:cmd.name,name:'/'+cmd.name,description:cmd.description || ''})),'');}slash.disabled=!commands.length;
  const caps=session?.agent?.agentCapabilities?.promptCapabilities ?? {};$('attach').disabled=!(caps.image || caps.audio || caps.embeddedContext);$('attach').title=$('attach').disabled?'连接 Agent 后，按其声明的附件能力启用':'支持：'+[caps.image?'图片':'',caps.audio?'音频':'',caps.embeddedContext?'文本文件':''].filter(Boolean).join('、');
  if(state.error)error(state.error);
  if(active!==state.current)select(state.current);
  const nextTurnSignature=JSON.stringify([session?.turn?.id,session?.turn?.status,session?.turn?.finishedAt]);
  if(nextTurnSignature!==turnSignature){if(lastTurn?.status==='running' && session?.turn?.status!=='running')expandedTurns.delete(lastTurn.id);lastTurn=session?.turn?{...session.turn}:null;turnSignature=nextTurnSignature;if(messages.size)rebuild();}
  settings.update(state);
}
function applyDelta(payload){
  if(payload.sessionId!==active)return;
  if(loading){deferred.push(payload);return;}
  let message=messages.get(payload.messageId);
  if(!message){
    if(payload.offset!==0){run(loadHistory());return;}
    message={id:payload.messageId,role:payload.role,content:'',at:payload.at,turnId:payload.turnId};messages.set(message.id,message);
  }
  if(payload.toolSummary){message.toolSummary=payload.toolSummary;settings.toolChanged(active,message.id);}
  if(payload.turnId)message.turnId=payload.turnId;
  if(payload.replace){
    // A history response may already contain the appended text.
    if(message.content.startsWith(payload.text) && message.content.length>payload.text.length && payload.role!=='tool')return;
    message.content=payload.text;replaceMessage(message);
  }else if(message.content.length===payload.offset){
    message.content+=payload.text;
    if(message.role==='thought' || blocks.at(-1)?.messageId!==message.id)replaceMessage(message);
    else {messageCache.delete(message.id);appendBlocks(blocks,payload.text,message.role,message.id);measureOffsets();schedule();}
  }else if(message.content.length<payload.offset+payload.text.length)run(loadHistory());
  $('empty-state').hidden=messages.size>0;
}
window.overlayHostBridge?.subscribe(({method,payload})=>{
  if(method==='acp.state'){state=payload;renderState();}
  if(method==='acp.delta')applyDelta(payload);
});
viewport.addEventListener('scroll',()=>{
  if(programmaticTop===null || Math.abs(viewport.scrollTop-programmaticTop)>1)
    following=viewport.scrollHeight-viewport.scrollTop-viewport.clientHeight<60;
  programmaticTop=null;schedule();
});
viewport.addEventListener('click',event=>{const link=event.target.closest('a');if(link){event.preventDefault();error('链接：'+link.href);}});
new ResizeObserver(()=>{heights.clear();measureOffsets();schedule();}).observe(viewport);
$('older').onclick=()=>run(loadHistory(historyStart,true));
$('new').onclick=()=>run(call('acp.session.create',{}));
$('hide').onclick=()=>run(call('acp.page.hide'));
$('cancel').onclick=()=>run(call('acp.session.cancel'));
$('steer').onclick=()=>{const text=$('input').value.trim();if(text)run(call('acp.session.steer',{sessionId:active,text}).then(()=>{$('input').value='';}));};
$('prompt').onsubmit=event=>{
  event.preventDefault();const text=$('input').value.trim();if((!text && !attachments.length) || $('send').disabled)return;
  const source=active,sent=attachments,payload=sent.map(({kind,name,mimeType,data,text,uri})=>({kind,name,...(mimeType?{mimeType}:{}),...(data!==undefined?{data}:{}),...(text!==undefined?{text}:{}),...(uri?{uri}:{})}));
  $('send').disabled=true;
  run(call('acp.prompt',{...(text?{text}:{}),newSession:!state.current,...(payload.length?{attachments:payload}:{})}).then(()=>{releaseAttachments(sent);if(active===source || !source){$('input').value='';$('input').style.height='';attachments=[];renderAttachments();}drafts.delete(source);following=true;}).finally(()=>renderAttachments()));
};
$('input').onkeydown=event=>{if(event.key==='Enter' && !event.shiftKey && !event.isComposing && event.keyCode!==229){event.preventDefault();$('prompt').requestSubmit();}};
$('input').oninput=()=>{$('input').style.height='auto';$('input').style.height=Math.min(150,$('input').scrollHeight)+'px';};
$('settings').onclick=()=>run(settings.open('session'));$('quick-settings').onclick=$('settings').onclick;$('empty-settings').onclick=()=>run(settings.open('startup'));
$('remote').onclick=()=>run(settings.open('remote'));
$('connect').onclick=()=>run((async()=>{let id=state.current;if(!id)id=(await call('acp.session.create',{})).sessionId;await call('acp.session.connect',{sessionId:id});})());
function toggleSidebar(value=!$('sidebar').hidden){$('sidebar').hidden=!value;$('sidebar-toggle').setAttribute('aria-expanded',String(value));}
$('sidebar-toggle').onclick=()=>toggleSidebar($('sidebar').hidden);
$('dismiss-error').onclick=()=>{$('error').hidden=true;};
$('slash').onchange=()=>{if(!slash.value)return;const command=state.session?.availableCommands?.find(item=>item.name===slash.value);$('input').value='/'+slash.value+' ';$('input').placeholder=command?.input?.hint || '输入指令参数';slash.value='';$('input').focus();};
const releaseAttachments=items=>{for(const item of items)if(item.previewUrl)URL.revokeObjectURL(item.previewUrl);};
function renderAttachments(){
  $('attachments').replaceChildren();
  for(const item of attachments){
    const card=el('div',undefined,'attachment');
    if(item.previewUrl){const img=el('img');img.src=item.previewUrl;img.alt=item.name;card.append(img);}
    card.append(el('span',item.loading?'正在读取…':item.name));card.title=item.name;
    const remove=el('button','×','quiet');remove.type='button';remove.setAttribute('aria-label','移除附件 '+item.name);remove.onclick=()=>{releaseAttachments([item]);attachments.splice(attachments.indexOf(item),1);renderAttachments();};card.append(remove);$('attachments').append(card);
  }
  const s=state.session ?? state.sessions?.find(item=>item.id===active);$('send').disabled=s?.status==='running' || Boolean(s?.busy) || attachments.some(item=>item.loading);
}
const addAttachment=item=>{if(attachments.length>=8)throw new Error('每轮最多 8 个附件');attachments.push(item);renderAttachments();};
$('resource').onclick=()=>run(settings.resource(addAttachment));
$('attach').onclick=()=>{$('file').value='';$('file').click();};
$('file').onchange=()=>run(addFiles([...$('file').files]));
async function addFiles(files){
  const caps=state.session?.agent?.agentCapabilities?.promptCapabilities ?? {};
  const knownAgent=Boolean(state.session?.agent);
  const destination=attachments;
  for(const file of files){
    if(destination.length>=8)throw new Error('每轮最多 8 个附件');
    if(file.size>6*1024*1024)throw new Error('单个附件上限 6 MiB：'+file.name);
    const kind=file.type.startsWith('image/')?'image':file.type.startsWith('audio/')?'audio':'text';
    if(knownAgent && !(kind==='text'?caps.embeddedContext:caps[kind]))throw new Error('当前 Agent 未提供'+({image:'图片',audio:'音频',text:'文本文件'})[kind]+'附件能力');
    if(kind==='text' && file.size>1000000)throw new Error('文本附件上限 1 MB');
    const estimated=kind==='text'?file.size:Math.ceil(file.size/3)*4;
    if(destination.reduce((sum,item)=>sum+(item.encodedSize ?? item.data?.length ?? item.text?.length ?? 0),0)+estimated>11500000)throw new Error('本轮附件总量过大，请减少图片或文件');
    const item={kind,name:file.name || ('粘贴图片-'+Date.now()+'.png'),mimeType:file.type || 'text/plain',loading:true,encodedSize:estimated};
    if(kind==='image')item.previewUrl=URL.createObjectURL(file);
    destination.push(item);if(destination===attachments)renderAttachments();
    try{
      if(kind==='text'){item.text=await file.text();if(item.text.includes('\0'))throw new Error('请选择文本文件：'+file.name);}
      else item.data=await new Promise((resolve,reject)=>{const reader=new FileReader();reader.onload=()=>resolve(reader.result.split(',')[1]);reader.onerror=()=>reject(new Error('文件读取失败'));reader.readAsDataURL(file);});
      item.loading=false;
    }catch(reason){const at=destination.indexOf(item);if(at>=0)destination.splice(at,1);releaseAttachments([item]);throw reason;}
    finally{if(destination===attachments)renderAttachments();}
  }
}
$('input').addEventListener('paste',event=>{
  const data=event.clipboardData;if(!data)return;
  let files=[...(data.items ?? [])].filter(item=>item.kind==='file' && item.type.startsWith('image/')).map(item=>item.getAsFile()).filter(Boolean);
  if(!files.length)files=[...(data.files ?? [])].filter(file=>file.type.startsWith('image/'));
  if(!files.length)return; // Ordinary text/HTML paste stays native to the textarea.
  event.preventDefault();
  const text=data.getData('text/plain');if(text){$('input').setRangeText(text,$('input').selectionStart,$('input').selectionEnd,'end');$('input').dispatchEvent(new Event('input'));}
  run(addFiles(files));
});
window.addEventListener('pagehide',()=>{const all=new Set([...attachments,...[...drafts.values()].flatMap(draft=>draft.attachments)]);releaseAttachments(all);closeChoice();});
run(call('acp.page.ready').then(value=>{state=value;renderState();}));
