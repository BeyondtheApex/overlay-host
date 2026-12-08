import {mkdir,readFile,writeFile,rename} from 'node:fs/promises';
import {dirname,join} from 'node:path';
import {isDeepStrictEqual} from 'node:util';
import {defaultPrompt,defaultDelivery,previousDefaultPrompt,previousDefaultDelivery} from './defaults.mjs';
import {questionBindings} from './presets.mjs';
const f=(type,description,extra={})=>({type,description,...extra});
const object=(properties={},required=[])=>({type:'object',properties,required,additionalProperties:false});
const output=f('object','Stored question-preset configuration and composed shortcut data.',{additionalProperties:true});
export async function activate(overlay){
  const call=(n,a={})=>overlay.host.call(n,a),directory=join(dirname((await call('overlay.profile.list')).databasePath),'plugins','data','clipboard-actions');
  await mkdir(directory,{recursive:true});const path=join(directory,'config.json');
  let config={prompt:defaultPrompt,delivery:defaultDelivery,tools:[],sessionMode:'new',sessionId:'',title:'剪贴板问答',maxImageDimension:2048,screenTarget:'cursor'};
  let migrated=false;
  try{
    const saved=JSON.parse(await readFile(path,'utf8'));config={...config,...saved};
    if(saved.prompt===previousDefaultPrompt){config.prompt=defaultPrompt;migrated=true;}
    // Host JSON objects may return with sorted keys; compare template values,
    // not serialization order, when recognizing an untouched previous default.
    if(isDeepStrictEqual(saved.delivery,previousDefaultDelivery)){config.delivery=defaultDelivery;migrated=true;}
  }catch(e){if(e.code!=='ENOENT')throw e;}
  let writing=Promise.resolve();
  const register=(n,description,schema,handler)=>overlay.commands.register('clipboard-actions.'+n,description,handler,{inputSchema:schema,outputSchema:output,toolVisible:false});
  const properties={prompt:f('string','Caller-owned prompt text stored in shortcut presets.',{minLength:1,maxLength:32000,pattern:'\\S'}),
    delivery:f('object','Opaque caller-owned delivery template interpreted by the target command, not executed by this configuration plugin.',{additionalProperties:true}),
    tools:f('array','Explicit command-name allowlist stored in the preset.',{uniqueItems:true,items:f('string','Registered command name.')}),
    sessionMode:f('string','Preset session policy.',{enum:['new','current','fixed']}),sessionId:f('string','Session identifier stored for fixed mode.'),
    title:f('string','Preset display title.',{minLength:1,maxLength:120}),maxImageDimension:f('integer','Maximum exported image edge in pixels.',{minimum:256,maximum:4096}),
    screenTarget:f('string','Capture target stored in the screen shortcut.',{enum:['cursor','primary','desktop','foreground']})};
  const publish=async value=>{for(const binding of questionBindings(value))await call('overlay.hotkey.default.register',binding);};
  register('config.get','Read question-preset configuration and editable shortcut chains',object(),()=>({config,defaultPrompt,defaultDelivery,bindings:questionBindings(config)}));
  register('config.set','Save question-preset configuration and update default shortcut chains',object(properties),input=>{
    const task=writing.then(async()=>{
      const next={...config,...input};
      if(next.sessionMode==='fixed'&&!next.sessionId.trim())throw Error('固定会话需要 sessionId');
      if(!Array.isArray(next.delivery?.steps)||!next.delivery.steps.length)throw Error('交付模板需要 steps');
      if(Buffer.byteLength(JSON.stringify(next))>128*1024)throw Error('Preset exceeds 128 KiB');
      await publish(next);
      await writeFile(path+'.tmp',JSON.stringify(next));await rename(path+'.tmp',path);config=next;
      return {config,bindings:questionBindings(config)};
    });writing=task.catch(()=>{});return task;
  });
  // Target plugins may be absent. The host marks unavailable chains as such;
  // activation and configuration never execute ACP, capture or display commands.
  await publish(config);
  if(migrated){await writeFile(path+'.tmp',JSON.stringify(config));await rename(path+'.tmp',path);}
  await call('overlay.plugin.settings.register',{url:'ovl-plugin://clipboard-actions/options.html'});
  return ()=>writing;
}
