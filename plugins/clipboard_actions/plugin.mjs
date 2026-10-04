import {mkdir,readFile,writeFile,rename} from 'node:fs/promises';
import {dirname,join} from 'node:path';
import {randomUUID} from 'node:crypto';
import {defaultPrompt,defaultDelivery} from './defaults.mjs';
const f=(type,description,extra={})=>({type,description,...extra});
const object=(properties={},required=[])=>({type:'object',properties,required,additionalProperties:false});
const output=f('object','Command result and configuration fields owned by the clipboard integration.',{additionalProperties:true});
export async function activate(overlay){
  const call=(n,a={})=>overlay.host.call(n,a),directory=join(dirname((await call('overlay.profile.list')).databasePath),'plugins','data','clipboard-actions');
  await mkdir(directory,{recursive:true});const path=join(directory,'config.json');
  // Reuse the command owner's live contract; do not maintain a competing copy
  // of ACP fields or import files across separately installed plugin packages.
  const deliveryContract=(await call('overlay.commands.describe',{name:'acp.prompt'})).inputSchema.properties.delivery;
  let config={prompt:defaultPrompt,delivery:defaultDelivery,tools:[],sessionMode:'new',sessionId:'',title:'剪贴板问答',maxImageDimension:2048};
  try{config={...config,...JSON.parse(await readFile(path,'utf8'))};}catch(e){if(e.code!=='ENOENT')throw e;}
  let writing=Promise.resolve(),starting=false,last={};
  const register=(n,description,schema,handler)=>overlay.commands.register('clipboard-actions.'+n,description,handler,{inputSchema:schema,outputSchema:output,toolVisible:false});
  const properties={prompt:f('string','Caller-owned default instructions; ACP does not add task-specific instructions.',{minLength:1,maxLength:32000}),delivery:deliveryContract,tools:f('array','Explicit Overlay tool allowlist; no unrelated commands are automatically exposed.',{uniqueItems:true,items:f('string','Registered Overlay command name.')}),sessionMode:f('string','new creates an independent session, current uses the current ACP session, fixed uses sessionId.',{enum:['new','current','fixed']}),sessionId:f('string','Local ACP session ID used only for fixed mode.'),title:f('string','New session and destination display title.',{minLength:1,maxLength:120}),maxImageDimension:f('integer','Maximum exported image edge in pixels.',{minimum:256,maximum:4096})};
  register('config.get','Read clipboard question preset',object(),()=>({config,defaultPrompt,defaultDelivery,shortcutId:'clipboard-actions.ask-latest',last}));
  register('config.set','Save clipboard question preset',object(properties),async input=>{
    const next={...config,...input};
    if(next.sessionMode==='fixed'&&!next.sessionId.trim())throw Error('固定会话需要 sessionId');
    if(!Array.isArray(next.delivery?.steps)||!next.delivery.steps.length)throw Error('交付模板需要 steps');
    if(Buffer.byteLength(JSON.stringify(next))>128*1024)throw Error('Preset exceeds 128 KiB');
    const task=writing.then(async()=>{await writeFile(path+'.tmp',JSON.stringify(next));await rename(path+'.tmp',path);config=next;});writing=task.catch(()=>{});await task;return {config};
  });
  const ask=async input=>{
    if(starting)throw Error('正在提交剪贴板，请稍候');starting=true;let exported,accepted=false;
    const settings=structuredClone(config),delivery=structuredClone(settings.delivery);
    delivery.context={...delivery.context,tabId:'clipboard-'+randomUUID(),title:settings.title,source:{}};
    try{
      exported=await call('overlay.clipboard.export',{...(input.id?{id:input.id}:{}),maxImageDimension:settings.maxImageDimension});
      delivery.context.source=exported.metadata;
      // Source acquisition and defaults belong here; ACP only receives standard
      // attachments and caller-owned delivery/continuation templates.
      const request={text:input.text??settings.prompt,attachments:exported.attachments,delivery};
      if(settings.sessionMode==='new')Object.assign(request,{newSession:true,makeCurrent:false,title:settings.title,tools:settings.tools});
      else {
        const sessionId=settings.sessionMode==='fixed'?settings.sessionId:(await call('acp.session.current.get')).sessionId;
        if(!sessionId)throw Error('当前没有 ACP 会话，请选择每次新会话或创建会话');
        request.sessionId=sessionId;
        await call('acp.session.configure',{sessionId,tools:settings.tools});
      }
      const result=await call('acp.prompt',request);accepted=true;last={...result,source:exported.metadata};return last;
    }catch(e){last={error:e.message};if(delivery.statusSteps)try{await call('overlay.command.sequence.run',{steps:delivery.statusSteps,inputs:{sessionId:'',turnId:'',context:delivery.context,text:'',status:'error',error:e.message,interaction:null,controls:[]}});}catch(error){last.deliveryError=error.message;}throw e;}
    finally{starting=false;if(exported&&!accepted)for(const a of exported.attachments)if(a.bufferId)await call('overlay.buffer.release',{id:a.bufferId}).catch(()=>{});}
  };
  const askLatest=register('ask.latest','Ask configured ACP about the newest retained clipboard item without opening ACP',object({text:f('string','Optional caller override for this request.',{minLength:1,maxLength:32000})}),ask);
  register('ask.item','Ask configured ACP about a particular history item',object({id:f('integer','Clipboard history item ID.',{minimum:1}),text:f('string','Optional caller override for this request.',{minLength:1,maxLength:32000})},['id']),ask);
  register('status','Read the latest clipboard submission and ACP turn state',object(),async()=>({...last,...(last.sessionId?await call('acp.turn.status',{sessionId:last.sessionId}):{})}));
  await overlay.commands.whenRegistered?.(askLatest);
  await call('overlay.hotkey.default.register',{id:'clipboard-actions.ask-latest',name:'询问最近剪贴板',key:65,modifiers:6,context:'global',mode:'press',steps:[{command:'clipboard-actions.ask.latest',args:{}}]});
  await call('overlay.plugin.settings.register',{url:'ovl-plugin://clipboard-actions/options.html'});
  return ()=>writing;
}
