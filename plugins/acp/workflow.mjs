import {randomUUID,createHash} from 'node:crypto';
import {readFile,writeFile,rename,unlink,readdir,stat,mkdir} from 'node:fs/promises';
import {join} from 'node:path';

const f=(type,description,extra={})=>({type,description,...extra});
const obj=(properties,required=[])=>({type:'object',properties,required,additionalProperties:false});
const replyChoice=obj({label:f('string','Short user-visible choice.',{minLength:1,maxLength:100}),response:f('string','User reply sent when selected.',{minLength:1,maxLength:4000})},['label','response']);
export const stepsSchema=f('array','Existing command sequence, with typed $input/$result references and $literal quoting.',{minItems:1,maxItems:64,items:obj({command:f('string','Registered command name.'),args:{description:'Typed arguments, resolved before target Schema validation.'},saveAs:f('string','Save this step result for later steps.'),repeat:f('integer','Execution count.',{minimum:1,maximum:32}),onError:f('array','Cleanup armed after this step succeeds and run only if the sequence later fails or is cancelled.',{minItems:1,maxItems:16,items:obj({command:f('string','Cleanup command executed under the original scope.'),args:{description:'Arguments bound immediately after the owning step succeeds.'}},['command'])})},['command'])});
export const deliverySchema=obj({
  steps:stepsSchema,
  statusSteps:{...stepsSchema,description:'Optional small status/permission update sequence; never receives streamed tokens.'},
  replySteps:{...stepsSchema,description:'Caller-defined continuation sequence. Inputs: context, form.response, sessionId, turnId.'},
  followupChoices:f('array','Caller-defined fixed follow-up choices, shown before optional model suggestions on completed answers. Requires replySteps.',{maxItems:3,items:replyChoice}),
  context:f('object','Caller-owned destination and preset variables, retained for continuation.',{additionalProperties:true}),
},['steps']);
export const interactionSchema=obj({
  binding:f('string','Host-bound interaction token; supplied by the MCP gateway, never chosen by the model.'),
  mode:f('string','clarify (default) asks a necessary question; followup offers optional next questions after a complete answer and does not wait for user input.',{enum:['clarify','followup']}),
  question:f('string','One necessary clarification question, or a short heading for optional follow-up links.',{minLength:1,maxLength:4000}),
  choices:f('array','Suggested user replies or next questions, never commands or JSON. For the default Ask preset, followup supplies exactly two predicted questions; fixed explanation and custom input are added by the client.',{minItems:1,maxItems:4,items:replyChoice}),
  allowCustom:f('boolean','Offer an editable user reply; defaults to true and must stay enabled for followup mode.'),
  customLabel:f('string','Label for the editable choice; defaults to 自定义.',{maxLength:100})
},['binding','question','choices']);

export async function materializeAttachments(items,call) {
  const result=[];let total=0;
  try {
    for(const original of items){
      const item={...original};
      if(item.bufferId!==undefined){
        if(item.data!==undefined || item.text!==undefined || item.kind==='link')throw Error('Buffer attachments cannot contain inline bytes or be links');
        const info=await call('overlay.buffer.query',{id:item.bufferId});
        if(!Number.isSafeInteger(info.size)||info.size<0||info.size>12*1024*1024||total+info.size>12*1024*1024)throw Error('附件超过 12 MiB');
        if(item.mimeType && item.mimeType!==info.mimeType)throw Error('Buffer MIME type mismatch');
        item.mimeType=info.mimeType;
        const chunks=[];
        for(let offset=0;offset<info.size;offset+=262144){
          const length=Math.min(262144,info.size-offset),chunk=await call('overlay.buffer.read',{id:item.bufferId,offset,length});
          if(chunk.buffer.generation!==info.generation)throw Error('Attachment changed while reading');
          const bytes=Buffer.from(chunk.base64,'base64');if(bytes.length!==length)throw Error('Incomplete attachment buffer');chunks.push(bytes);
        }
        const bytes=Buffer.concat(chunks);
        if(item.kind==='text')item.text=new TextDecoder('utf-8',{fatal:true}).decode(bytes);else item.data=bytes.toString('base64');
      }
      delete item.bufferId;delete item.consumeBuffer;
      total+=item.data?Buffer.from(item.data,'base64').length:Buffer.byteLength(item.text??'');
      if(total>12*1024*1024)throw Error('附件超过 12 MiB');
      result.push(item);
    }
    return result;
  } finally {
    for(const item of items)if(item.bufferId!==undefined && item.consumeBuffer)await call('overlay.buffer.release',{id:item.bufferId}).catch(()=>{});
  }
}

export function createWorkflow({call,directory,sessions,scope,persist,stopped}) {
  const retryDirectory=join(directory,'retry');
  const snapshotName=id=>'retry-'+createHash('sha256').update(id).digest('hex')+'.json';
  const snapshotPath=id=>join(retryDirectory,snapshotName(id));
  let snapshotQueue=Promise.resolve(),snapshotBytes;
  const snapshotSizes=new Map();
  const withSnapshots=operation=>{
    const result=snapshotQueue.then(async()=>{
      if(snapshotBytes===undefined){
        await mkdir(retryDirectory,{recursive:true});
        // Move old snapshots once. Ordinary requests never scan history files.
        for(const name of await readdir(directory))if(/^retry-[a-f0-9]+\.json$/.test(name))await rename(join(directory,name),join(retryDirectory,name));
        snapshotBytes=0;
        for(const name of await readdir(retryDirectory))if(name.endsWith('.json')){const bytes=(await stat(join(retryDirectory,name))).size;snapshotSizes.set(name,bytes);snapshotBytes+=bytes;}
      }
      return operation();
    });snapshotQueue=result.catch(()=>{});return result;
  };
  const pending=new Map();
  const wait=async result=>{
    if(!result?.operation)return result;
    const deadline=Date.now()+90000;
    for(;;){
      if(stopped())throw Error('ACP plugin stopped');
      const op=await call('overlay.operation.query',{id:result.operation});
      if(op.state==='succeeded')return op.result;
      if(['failed','canceled'].includes(op.state))throw Error(op.error||op.result?.error||'Delivery command failed');
      if(Date.now()>deadline)throw Error('交付确认超时，不会自动重复执行');
      await new Promise(r=>setTimeout(r,80));
    }
  };
  const run=(steps,inputs,allowed)=>call('overlay.command.sequence.run',{steps,inputs,...(allowed!==null?{allowedCommands:allowed}:{})}).then(wait);
  const validateDelivery=input=>{
    if(!input)return;
    if(!Array.isArray(input.steps)||!input.steps.length)throw Error('delivery.steps is required');
    if(Buffer.byteLength(JSON.stringify(input))>128*1024)throw Error('Delivery template exceeds 128 KiB');
  };
  const prepare=(session,input)=>{
    if(input.expectedTurnId!==undefined && session.turn?.id!==input.expectedTurnId)throw Error('此操作对应旧回复，请使用最新结果中的操作');
    if(input.delivery!==undefined){
      validateDelivery(input.delivery);
      session.workflow={...session.workflow,delivery:structuredClone(input.delivery),allowedCommands:scope(),binding:session.workflow?.binding??randomUUID()};
    }
    // On a restricted continuation, preserve the intersection, never restore a
    // broader scope from persisted templates.
    if(session.workflow && scope()!==null){const allowed=scope();session.workflow.allowedCommands=session.workflow.allowedCommands===null?allowed:session.workflow.allowedCommands.filter(x=>allowed.includes(x));}
    pending.delete(session.id);
  };
  const release=session=>{pending.delete(session.id);controls.delete(session.id);};
  const revoke=async session=>{
    for(const id of new Set([session.workflow?.actionId,session.workflow?.controlId].filter(Boolean)))await call('command-templates.action.revoke',{id}).catch(()=>{});
    if(session.workflow){delete session.workflow.actionId;delete session.workflow.controlId;}release(session);
  };
  const snapshot=(session,text,attachments)=>withSnapshots(async()=>{
    const name=snapshotName(session.id),file=snapshotPath(session.id),data=JSON.stringify({turnId:session.turn.id,text,attachments});
    const bytes=Buffer.byteLength(data),total=snapshotBytes-(snapshotSizes.get(name)??0)+bytes;
    if(total>128*1024*1024)throw Error('待重试附件缓存超过 128 MiB，请删除不需要的失败会话');
    await writeFile(file+'.tmp',data);await rename(file+'.tmp',file);snapshotSizes.set(name,bytes);snapshotBytes=total;
  });
  const clearSnapshot=session=>withSnapshots(async()=>{
    await unlink(snapshotPath(session.id)).catch(e=>{if(e.code!=='ENOENT')throw e;});
    const name=snapshotName(session.id);snapshotBytes-=snapshotSizes.get(name)??0;snapshotSizes.delete(name);
  });
  const retry=session=>withSnapshots(async()=>{
    const saved=JSON.parse(await readFile(snapshotPath(session.id),'utf8'));
    if(saved.turnId!==session.turn?.id)throw Error('没有可重试的当前请求');
    return {sessionId:session.id,text:saved.text,attachments:saved.attachments,expectedTurnId:session.turn.id};
  });
  const request=input=>{
    const session=[...sessions.values()].find(s=>s.workflow?.binding===input.binding);
    if(!session || session.status!=='running' || !session.workflow.delivery.replySteps)throw Error('This session has no caller-configured reply template');
    if(pending.has(session.id))throw Error('An interaction is already pending for this turn');
    const mode=input.mode??'clarify';
    if(mode==='followup' && (input.choices.length!==2 || input.allowCustom===false))throw Error('Followup requires exactly two predicted questions and an enabled custom reply; the client adds fixed choices.');
    pending.set(session.id,{mode,question:input.question,choices:input.choices.map(c=>({label:c.label,values:{response:c.response}})),...(input.allowCustom!==false?{customLabel:input.customLabel||'自定义'}:{})});
    return {accepted:true,instruction:mode==='followup'
      ?'The client will append these optional links after your answer. Now provide the complete final answer; do not repeat the links, call this tool again, or wait for a reply.'
      :'The client will present the clarification choices when this turn ends. Finish the turn now; do not repeat this tool call or wait for a reply.'};
  };
  const controls=new Map();
  const setControl=async(session,kind)=>{
    const w=session.workflow;if(!w)return;
    if(w.controlId){await call('command-templates.action.revoke',{id:w.controlId}).catch(()=>{});delete w.controlId;}
    controls.delete(session.id);
    if(!kind)return;
    const command=kind==='cancel'?'acp.session.cancel':kind==='retry'?'acp.turn.retry':'acp.delivery.retry';
    const label=kind==='cancel'?'取消':kind==='retry'?'重试本次请求':'重新交付结果';
    const action=await call('command-templates.action.create',{question:'',choices:[{label}],steps:[{command,args:{sessionId:session.id,expectedTurnId:session.turn.id}}],transient:true,...(w.allowedCommands!==null?{allowedCommands:w.allowedCommands}:{})});
    w.controlId=action.id;controls.set(session.id,[action]);
  };
  const payload=(session,status,interaction=null)=>({sessionId:session.id,turnId:session.turn.id,status,text:session.messages.filter(m=>m.turnId===session.turn.id&&m.role==='assistant').at(-1)?.content??'',error:session.turn.error??'',interaction,controls:controls.get(session.id)??[],context:session.workflow?.delivery.context??{}});
  const deliver=async(session,status,{interaction=null,final=false}={})=>{
    const w=session.workflow;if(!w)return;
    const steps=final?w.delivery.steps:w.delivery.statusSteps;if(!steps)return;
    if(final && !controls.has(session.id) && w.controlId){try{controls.set(session.id,[await call('command-templates.action.resolve',{id:w.controlId})]);}catch{}}
    if(status==='running')await setControl(session,'cancel');
    session.turn.deliveryStatus='running';
    try{await run(steps,payload(session,status,interaction),w.allowedCommands);session.turn.deliveryStatus='completed';delete session.turn.deliveryError;}
    catch(e){session.turn.deliveryStatus='error';session.turn.deliveryError=e.message;}
    await persist();
  };
  const finish=async session=>{
    const w=session.workflow,turn=session.turn;let interaction=null;
    const question=pending.get(session.id);pending.delete(session.id);
    await setControl(session,['error','interrupted','cancelled'].includes(turn.status)?'retry':null);
    if(w?.delivery.replySteps && turn.status==='completed'){
      try{
        const clarification=Boolean(question && question.mode!=='followup');
        const choices=[...(clarification?[]:(w.delivery.followupChoices??[]).map(c=>({label:c.label,values:{response:c.response}}))),...(question?.choices??[])];
        if(!question||question.customLabel)choices.push({label:question?.customLabel??'自定义',fields:[{name:'response',label:'继续提问或补充要求',type:'string',required:true,maxLength:4000}]});
        // The reply sequence is supplied by the caller; this module has no
        // knowledge of Markdown, clipboard, solution prompts or destination IDs.
        const inputs={context:w.delivery.context??{},sessionId:session.id,turnId:turn.id};
        const steps=w.delivery.replySteps.map(step=>({...step,args:bindReply(step.args,inputs)}));
        const action=await call('command-templates.action.create',{question:question?.question??'',choices,steps,context:inputs,transient:!clarification,...(w.allowedCommands!==null?{allowedCommands:w.allowedCommands}:{})});
        w.actionId=action.id;
        if(clarification){interaction=action;turn.interactionId=action.id;}
        else {controls.set(session.id,[action]);w.controlId=action.id;}
      }catch(e){turn.deliveryStatus='error';turn.deliveryError=e.message;await persist();return;}
    }
    await deliver(session,interaction?'waiting':turn.status,{interaction,final:true});
    if(turn.status==='completed')await clearSnapshot(session);
  };
  // Bind stable continuation context now, preserving $input.form references for
  // the eventual click. No eval, text interpolation or model-produced commands.
  const bindReply=(v,inputs)=>{
    if(Array.isArray(v))return v.map(x=>bindReply(x,inputs));
    if(v && typeof v==='object'){
      if(Object.keys(v).length===1 && Object.hasOwn(v,'$literal'))return v;
      if(Object.keys(v).length===1 && typeof v.$input==='string' && !v.$input.startsWith('form.') && !v.$input.startsWith('action.')){
        let value=inputs;for(const key of v.$input.split('.').filter(Boolean)){if(value===null||!Object.hasOwn(value,key))throw Error('Missing reply binding: '+v.$input);value=value[key];}
        return {$literal:structuredClone(value)};
      }
      return Object.fromEntries(Object.entries(v).map(([k,x])=>[k,bindReply(x,inputs)]));
    }
    return v;
  };
  const permission=async(session,id,params)=>{
    if(!session.workflow?.delivery.statusSteps)return;
    const action=await call('command-templates.action.create',{question:params.toolCall?.title||'Agent 请求授权',choices:[...params.options.map(o=>({label:o.name,values:{optionId:o.optionId,outcome:'selected'}})),{label:'拒绝',values:{optionId:'cancelled',outcome:'cancelled'}}],steps:[{command:'acp.permission.respond',args:{requestId:id,optionId:{$input:'form.optionId'},outcome:{$input:'form.outcome'}}}],expiresInMs:1800000,...(session.workflow.allowedCommands!==null?{allowedCommands:session.workflow.allowedCommands}:{})});
    await deliver(session,'permission',{interaction:action});
    return action.id;
  };
  const recover=async session=>{if(session.turn?.status==='interrupted'&&session.workflow?.delivery.statusSteps&&!session.busy){session.busy='recover';try{await setControl(session,'retry');await deliver(session,'interrupted');}finally{delete session.busy;}}};
  return {prepare,revoke,release,snapshot,retry,clearSnapshot,request,finish,deliver,permission,recover};
}
