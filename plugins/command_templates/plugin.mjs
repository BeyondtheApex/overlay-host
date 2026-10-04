import {mkdir,readFile,writeFile,rename} from 'node:fs/promises';
import {dirname,join} from 'node:path';
import {randomUUID} from 'node:crypto';
import {field,object,steps,actionCreate,validateForm,publicAction} from './contracts.mjs';
export async function activate(overlay){
  const call=(n,a={})=>overlay.host.call(n,a),directory=join(dirname((await call('overlay.profile.list')).databasePath),'plugins','data','command-templates');
  await mkdir(directory,{recursive:true});const path=join(directory,'state.json');let saved={templates:{},actions:{}};
  try{saved=JSON.parse(await readFile(path,'utf8'));}catch(e){if(e.code!=='ENOENT')throw e;}
  const templates=new Map(Object.entries(saved.templates??{})),actions=new Map(Object.entries(saved.actions??{}));let queue=Promise.resolve(),closed=false;
  for(const r of actions.values())if(r.status==='submitting'){r.status='interrupted';r.error='软件在提交时中断，请检查会话后重新发起。';}
  const persist=()=>{const data=JSON.stringify({templates:Object.fromEntries(templates),actions:Object.fromEntries(actions)});const job=queue.then(async()=>{await writeFile(path+'.tmp',data);await rename(path+'.tmp',path);});queue=job.catch(()=>{});return job;};
  const scope=()=>overlay.host.context?.().allowedCommands??null;
  const schemaResult=field('object','Command-template or action result.',{additionalProperties:true});
  const register=(name,description,schema,fn)=>overlay.commands.register('command-templates.'+name,description,fn,{inputSchema:schema,outputSchema:schemaResult,toolVisible:false});
  const name=field('string','Saved template identifier.',{pattern:'^[a-zA-Z0-9_.-]{1,100}$'});
  const getTemplate=id=>{const v=templates.get(id);if(!v)throw Error('Template not found: '+id);return v;};
  const validateSteps=async list=>{if(!Array.isArray(list)||!list.length||list.length>64)throw Error('Invalid template steps');for(const step of list){if(!step||typeof step.command!=='string')throw Error('Invalid command step');await call('overlay.commands.describe',{name:step.command});}};
  const run=(list,inputs,allowed)=>call('overlay.command.sequence.run',{steps:list,inputs,...(allowed?{allowedCommands:allowed}:{})});
  register('list','List stored reusable command templates',object(),()=>({templates:[...templates].map(([id,t])=>({id,title:t.title,revision:t.revision}))}));
  register('get','Read a reusable command template',object({id:name},['id']),({id})=>({id,...getTemplate(id)}));
  register('save','Save a caller-owned command sequence template',object({id:name,title:field('string','Display title.'),steps,expectedRevision:field('integer','Optional optimistic revision.',{minimum:0})},['id','steps']),async input=>{
    if(Buffer.byteLength(JSON.stringify(input))>256*1024)throw Error('Template exceeds 256 KiB');
    if(!templates.has(input.id)&&templates.size>=256)throw Error('Too many saved templates');
    const old=templates.get(input.id);if(input.expectedRevision!==undefined&&input.expectedRevision!==(old?.revision??0))throw Error('Template changed; reload before saving');
    // Restricted tool calls cannot edit a global template with a broader stored scope.
    const allowed=scope();if(allowed && old)throw Error('Restricted callers cannot replace saved templates');
    await validateSteps(input.steps);const value={title:input.title??input.id,steps:input.steps,revision:(old?.revision??0)+1,allowedCommands:allowed};
    templates.set(input.id,value);await persist();return {id:input.id,revision:value.revision};
  });
  register('run','Execute a stored template with typed input variables',object({id:name,inputs:field('object','Runtime input variables.',{additionalProperties:true})},['id']),({id,inputs={}})=>{const t=getTemplate(id);return run(t.steps,inputs,t.allowedCommands);});
  register('delete','Delete a saved command template',object({id:name},['id']),async({id})=>{if(scope())throw Error('Restricted callers cannot delete templates');templates.delete(id);await persist();return {deleted:true};});
  register('action.create','Register a scoped in-application form and callback sequence',actionCreate,async input=>{
    await validateSteps(input.steps);
    if(Buffer.byteLength(JSON.stringify(input))>256*1024)throw Error('Action definition exceeds 256 KiB');
    for(const c of input.choices){const names=(c.fields??[]).map(f=>f.name);if(new Set(names).size!==names.length)throw Error('Duplicate form field');}
    for(const [id,r]of actions)if(r.expiresAt<Date.now())actions.delete(id);
    if(actions.size>=256){const removable=[...actions].find(([,r])=>!['open','submitting'].includes(r.status))??[...actions].find(([,r])=>r.transient&&r.status==='open');if(removable)actions.delete(removable[0]);else throw Error('Too many pending interactions');}
    const record={...structuredClone(input),id:randomUUID(),status:'open',createdAt:Date.now(),expiresAt:Date.now()+(input.expiresInMs??604800000),allowedCommands:input.allowedCommands?(scope()===null?input.allowedCommands:input.allowedCommands.filter(x=>scope().includes(x))):scope()};
    actions.set(record.id,record);await persist();return publicAction(record);
  });
  const id=field('string','Opaque action-group identifier generated by action.create.');
  const lookup=value=>{const r=actions.get(value);if(!r)throw Error('动作不存在或已过期');if(r.expiresAt<Date.now())r.status='expired';return r;};
  register('action.resolve','Read a public action descriptor without commands or private context',object({id},['id']),({id})=>publicAction(lookup(id)));
  register('action.revoke','Invalidate old in-application actions',object({id},['id']),async({id})=>{const r=lookup(id);if(r.status==='open')r.status='revoked';await persist();return publicAction(r);});
  register('action.submit','Submit validated form values exactly once',object({id,choiceId:field('string','Chosen action identifier from the public descriptor.'),values:field('object','Only declared editable fields may be supplied.',{additionalProperties:true})},['id','choiceId']),async input=>{
    const r=lookup(input.id);if(r.status!=='open')return publicAction(r);
    if(!/^\d+$/.test(input.choiceId)||!r.choices[Number(input.choiceId)])throw Error('Unknown action choice');
    const form=validateForm(r.choices[Number(input.choiceId)],input.values??{});r.status='submitting';r.error='';
    try{await persist();}catch(error){r.status='open';throw error;}
    // Acknowledge the click before starting a potentially asynchronous command sequence.
    setImmediate(async()=>{try{
      const result=await run(r.steps,{context:r.context??{},form,action:{id:r.id,choiceId:input.choiceId}},r.allowedCommands);
      r.operation=result.operation;
      if(result.operation){const deadline=Date.now()+90000;for(;;){if(closed)return;if(Date.now()>deadline)throw Error('动作确认超时，请检查目标状态；不会自动重复执行');const op=await call('overlay.operation.query',{id:result.operation});if(op.state==='succeeded')break;if(['failed','canceled'].includes(op.state))throw Error(op.error||'动作执行失败');await new Promise(resolve=>setTimeout(resolve,100));}}
      r.status='submitted';
    }catch(e){r.status='failed';r.error=e.message;}finally{try{await persist();}catch(e){r.status='failed';r.error='动作状态保存失败：'+e.message;}}});
    return publicAction(r);
  });
  return async()=>{closed=true;await persist();await queue;};
}
