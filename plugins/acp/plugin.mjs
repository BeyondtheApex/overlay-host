import {readFile,writeFile,mkdir,rename} from 'node:fs/promises';
import {dirname,join,resolve,isAbsolute} from 'node:path';
import {randomUUID,createHash} from 'node:crypto';
import {AcpConnection} from './connection.mjs';
import {SessionStore} from './store.mjs';
import {SessionLibrary,listSchema,policySchema,cleanupSchema,validatePolicy} from './session-library.mjs';
import {createWorkflow,deliverySchema,interactionSchema,materializeAttachments} from './workflow.mjs';
import * as outputSchemas from './output-schemas.mjs';
import {clientCapabilities,offered,validateOption,applySessionState,applySessionUpdate,mergeTool,briefMessage} from './protocol.mjs';
import {providerSettings,configureProvider} from './provider.mjs';
const object=(properties={},required=[])=>({type:'object',properties,required,additionalProperties:false});
const string={type:'string'};
const sessionId={type:'string',minLength:1,description:'Local ACP session ID. When omitted, use the current session.'};
const idSchema=object({sessionId});
const agentKey=(config,cwd)=>createHash('sha256').update(JSON.stringify([config.command,config.args,config.env,cwd])).digest('hex');

export async function activate(overlay) {
  const call=(name,args={})=>overlay.host.call(name,args);
  const profile=await call('overlay.profile.list');
  const directory=join(dirname(profile.databasePath),'plugins','data','acp');
  await mkdir(directory,{recursive:true});
  const read=async(name,fallback)=>{try{return JSON.parse(await readFile(join(directory,name),'utf8'));}catch(error){if(error.code==='ENOENT')return fallback;throw new Error(`Cannot read ACP ${name}: ${error.message}`);}};
  let config={command:'',args:[],cwd:process.cwd(),env:{},width:760,height:620,requestTimeoutMs:30000,turnTimeoutMs:1800000,...await read('config.json',{})};
  const store=new SessionStore(directory);
  const saved=await store.load({lazy:true});
  const sessions=new Map();
  let current=store.has(saved.current)?saved.current:null, page=0,view=0,visible=false,pageReady=false,pagePromise,stopped=false;
  const connections=new Map(), permissions=new Map(), dirty=new Map();
  let publishTimer, persistTimer, writeQueue=Promise.resolve(), lastError='';
  const enqueueWrite=(file,value)=>{
    const text=JSON.stringify(value);
    const result=writeQueue.then(async()=>{const path=join(directory,file);await writeFile(path+'.tmp',text);await rename(path+'.tmp',path);});
    writeQueue=result.catch(error=>{lastError=`Save failed: ${error.message}`;});
    return result;
  };
  const persist=async()=>{await store.save(sessions,current);library.trim();};
  const workflow=createWorkflow({call,directory,sessions,scope:()=>overlay.host.context?.().allowedCommands??null,persist,stopped:()=>stopped});
  const release=session=>{connections.get(session.id)?.connection.close();connections.delete(session.id);session.connection='disconnected';workflow.release(session);};
  const library=new SessionLibrary(store,sessions,{
    current:()=>current,clearCurrent:id=>{if(current===id)current=null;},
    release,revoke:session=>workflow.revoke(session),persist,
    hasPermission:id=>[...permissions.values()].some(item=>item.sessionId===id),
    remove:session=>removeLocal(session),
  },await read('ask-policy.json',{}));
  if(current)library.get(current);
  const runningTasks=new Set();
  const defer=task=>setImmediate(()=>{
    if(stopped)return;
    const promise=task();runningTasks.add(promise);
    void promise.catch(report).finally(()=>runningTasks.delete(promise));
  });
  const scheduleSave=()=>{if(stopped)return;if(!persistTimer)persistTimer=setTimeout(()=>{persistTimer=null;void persist().catch(report);},1000);};
  const details=session=>session?{...Object.fromEntries(Object.entries(session).filter(([key])=>!['messages','legacyMessages','agentKey','workflow','recoverPending'].includes(key))),messageCount:session.messageCount ?? Object.getOwnPropertyDescriptor(session,'messages')?.value?.length ?? null}:null;
  const metadata=(input={})=>{const {sessions:listed,...collection}=library.list(input);return {page,view,visible,current,error:lastError,clientCapabilities,session:details(library.get(current)),sessions:listed,collection,permissions:[...permissions.values()].map(({request,actionId,...item})=>item)};};
  // Page creation is asynchronous in CEF. The document subscribes before its
  // ready call and then loads metadata/history, so no deltas need sending into
  // a pending browser (which otherwise leaves a false permanent UI error).
  const event=(method,payload)=>{if(page && pageReady && !stopped)void call('overlay.page.event',{page,method,payload}).catch(error=>{lastError=error.message;});};
  const publish=()=>{if(!stopped)event('acp.state',metadata());};
  const report=error=>{lastError=String(error.message || error);publish();};
  const flush=()=>{clearTimeout(publishTimer);publishTimer=null;for(const patch of dirty.values())event('acp.delta',patch);dirty.clear();};
  const patch=(session,message,text,replace=false)=>{
    store.touch(session.id);
    const key=session.id+':'+message.id;
    const previous=dirty.get(key);
    if(replace || !previous)dirty.set(key,{sessionId:session.id,messageId:message.id,turnId:message.turnId,index:session.messages.indexOf(message),role:message.role,at:message.at,offset:replace?0:message.content.length-text.length,text,replace,...(message.tool?{toolSummary:briefMessage(message).toolSummary}:{})});
    else previous.text+=text;
    if(!publishTimer)publishTimer=setTimeout(flush,40);
    scheduleSave();
  };
  const add=(session,role,content,extra={})=>{const message={id:randomUUID(),role,content,at:Date.now(),...extra};session.messages.push(message);session.messageCount=session.messages.length;session.updatedAt=Date.now();patch(session,message,content,true);return message;};
  const get=input=>{const session=library.get(input?.sessionId ?? current);if(!session)throw new Error('ACP session not found');return session;};
  const clearPermissions=session=>{for(const [id,item] of permissions)if(item.sessionId===session.id){item.request.reply({outcome:{outcome:'cancelled'}});if(item.actionId)void call('command-templates.action.revoke',{id:item.actionId}).catch(()=>{});permissions.delete(id);}};
  const serverConfig=async session=>session.tools.length?[await call('mcp.gateway.server.config',{tools:session.tools,port:config.port ?? 43127,...(session.workflow?.delivery.replySteps?{bindings:{'acp.interaction.request':{binding:session.workflow.binding}}}:{})})]:[];
  const getAgent=async session=>{
    if(stopped)throw Error('ACP plugin stopped');
    if(session.agentSessionId && session.agentKey!==agentKey(config,resolve(session.cwd)))throw new Error('Agent 启动配置已改变，请新建会话；旧会话不会交给另一个 Agent');
    let entry=connections.get(session.id);
    if(entry){await entry.initializing;return entry;}
    if(!config.command.trim())throw new Error('请先在 ACP 设置中配置 Agent 可执行文件');
    entry={loading:false};session.connection='connecting';delete session.connectionError;publish();
    const connection=new AcpConnection({...config,cwd:session.cwd},message=>{
      if(['_auth/status_update','auth/status_update','authentication/status_update'].includes(message.method)){
        session.authStatus=message.params;publish();return;
      }
      if(message.method!=='session/update')return;
      if(!session.agentSessionId){(entry.earlyUpdates ??= []).push(message);return;}
      if(message.params?.sessionId!==session.agentSessionId)return;
      const update=message.params.update;
      if(!update)return;
      if(applySessionUpdate(session,update)){publish();scheduleSave();return;}
      if(entry.loading && !entry.importing)return;
      if(['agent_message_chunk','agent_thought_chunk','user_message_chunk'].includes(update.sessionUpdate) && update.content?.type==='text') {
        const role=update.sessionUpdate==='agent_thought_chunk'?'thought':update.sessionUpdate==='user_message_chunk'?'user':'assistant';
        let target=session.messages.at(-1);
        if(target?.role!==role || target.turnId!==session.turn?.id)target=add(session,role,'',{turnId:session.turn?.id});
        target.content+=update.content.text;patch(session,target,update.content.text);
      } else if(['tool_call','tool_call_update'].includes(update.sessionUpdate)) {
        let target=session.messages.find(item=>item.toolCallId===update.toolCallId && item.turnId===session.turn?.id);
        if(!target)target=add(session,'tool','',{toolCallId:update.toolCallId,turnId:session.turn?.id});
        mergeTool(target,update);
        patch(session,target,target.content,true);
      }
    },request=>{
      if(request.params.sessionId!==session.agentSessionId || session.status!=='running')return request.reply({outcome:{outcome:'cancelled'}});
      const id=randomUUID();permissions.set(id,{id,sessionId:session.id,params:request.params,request});publish();
      void workflow.permission(session,id,request.params).then(actionId=>{const item=permissions.get(id);if(item)item.actionId=actionId;else if(actionId)void call('command-templates.action.revoke',{id:actionId}).catch(()=>{});}).catch(report);
    },error=>{
      if(connections.get(session.id)===entry){connections.delete(session.id);session.connection='disconnected';}
      clearPermissions(session);
      publish();scheduleSave();
    });
    entry.connection=connection; connections.set(session.id,entry);
    entry.initializing=(async()=>{
      const initialized=await connection.start();
      session.agent=initialized;session.connection='connected';publish();scheduleSave();
    })().catch(error=>{session.connection='error';session.connectionError=error.message;publish();connection.close(error);throw error;});
    await entry.initializing;return entry;
  };
  const connect=async session=>{
    const entry=await getAgent(session);
    if(entry.ready)return entry.ready;
    entry.ready=(async()=>{
      const connection=entry.connection,initialized=session.agent;
      const mcpServers=await serverConfig(session);
      entry.mcpServers=mcpServers;
      const cwd=resolve(session.cwd || config.cwd || process.cwd());
      const supportsRoots=offered(initialized.agentCapabilities?.sessionCapabilities?.additionalDirectories);
      if(session.additionalDirectories.length && !supportsRoots)throw new Error('此 Agent 未声明 additionalDirectories 能力，请清空附加目录或换用支持的 Agent');
      const roots=supportsRoots?{additionalDirectories:session.additionalDirectories}:{};
      let result;
      if(session.agentSessionId && session.agentKey===agentKey(config,cwd)) {
        const resume=!session.importHistory && offered(initialized.agentCapabilities?.sessionCapabilities?.resume);
        if(!resume && !initialized.agentCapabilities?.loadSession)throw new Error('Agent 不支持恢复此会话，请显式创建新会话');
        entry.loading=true;
        entry.importing=Boolean(session.importHistory);
        try {result=await connection.request(resume?'session/resume':'session/load',{sessionId:session.agentSessionId,cwd,mcpServers,...roots});}
        finally {entry.loading=false;entry.importing=false;}
        delete session.importHistory;
      } else {
        if(session.agentSessionId)throw new Error('Agent 配置已改变，请显式创建新会话');
        result=await connection.request('session/new',{cwd,mcpServers,...roots});
        if(typeof result?.sessionId!=='string')throw new Error('Agent returned no session ID');
        session.agentSessionId=result.sessionId;session.agentKey=agentKey(config,cwd);
      }
      applySessionState(session,result);session.connection='ready';delete session.connectionError;publish();scheduleSave();
      for(const message of entry.earlyUpdates ?? [])connection.onUpdate(message);entry.earlyUpdates=[];
      return connection;
    })().catch(error=>{entry.ready=null;session.connectionError=error.message;publish();throw error;});
    return entry.ready;
  };
  const ensurePage=async()=>{
    if(pagePromise)return pagePromise;
    pagePromise=(async()=>{
      if(page){try{await call('overlay.page.status',{page});return;}catch{page=0;view=0;pageReady=false;}}
      const target=(await call('overlay.scene.outputs.list')).find(item=>item.kind==='desktop.overlay');
      if(!target)throw new Error('desktop output is unavailable');
      const created=await call('overlay.page.create',{url:'ovl-plugin://acp/index.html',width:config.width,height:config.height,topmost:false});
      page=created.page;view=created.view;pageReady=false;
      try {await call('overlay.page.attach',{page,output:target.id,x:Math.max(0,(target.width-config.width)/2),y:Math.max(0,(target.height-config.height)/2),width:config.width,height:config.height,interactive:true});visible=true;}
      catch(error){await call('overlay.page.destroy',{page}).catch(()=>{});page=0;view=0;throw error;}
    })();
    try{await pagePromise;}finally{pagePromise=null;}
  };
  const create=input=>{
    library.trim(Date.now(),15);if(sessions.size>=128)throw Error('同时运行或保存的会话过多，请稍后重试');
    const id=input.id || randomUUID();if(sessions.has(id)||store.has(id))throw new Error('session already exists');
    const cwd=input.cwd || config.cwd;if(!isAbsolute(cwd))throw new Error('工作目录必须是绝对路径');
    if((input.additionalDirectories ?? []).some(path=>!isAbsolute(path)))throw new Error('附加目录必须是绝对路径');
    const session={id,kind:input.kind ?? (input.delivery && input.makeCurrent===false?'ask':'chat'),title:input.title || '新会话',createdAt:Date.now(),updatedAt:Date.now(),archivedAt:null,cwd,additionalDirectories:input.additionalDirectories ?? [],tools:input.tools ?? [],messages:[],messageCount:0,status:'idle',connection:'disconnected',turn:null};
    sessions.set(id,session);if(input.makeCurrent!==false)current=id;scheduleSave();publish();return session;
  };
  const register=(name,summary,schema,handler,metadata={})=>overlay.commands.register(name,summary,handler,{inputSchema:schema,...metadata});
  const idle=session=>{if(session.status==='running' || session.busy || session.connection==='connecting')throw new Error('请先停止当前任务或等待操作完成');};
  const exclusive=async(session,operation,fn)=>{idle(session);session.busy=operation;publish();try{return await fn();}finally{delete session.busy;publish();scheduleSave();}};
  const removeLocal=async session=>{
    clearPermissions(session);release(session);await workflow.revoke(session);await workflow.clearSnapshot(session);
    await store.remove(session.id);sessions.delete(session.id);if(current===session.id)current=null;await persist();
  };
  const changeConfig=async next=>{
    for(const session of sessions.values())idle(session);
    if(!isAbsolute(next.cwd))throw new Error('默认工作目录必须是绝对路径');
    await enqueueWrite('config.json',next);
    for(const entry of connections.values())entry.connection.close();connections.clear();config=next;publish();return config;
  };
  register('acp.config.get','Read ACP configuration',object(),()=>config,{toolVisible:false,outputSchema:outputSchemas.config});
  register('acp.config.set','Configure ACP Agent',object({command:{...string,description:"Agent executable or ACP adapter command resolved from PATH, or its absolute filesystem path."},args:{description:"Agent process arguments passed as separate argv entries; no shell splitting is performed.",type:'array',items:string},cwd:{...string,description:"Working directory for the Agent session or process."},env:{description:"Environment variable overrides for the Agent process; string values are merged into the inherited environment.",type:'object',additionalProperties:string},width:{description:"Width of the target rectangle or viewport in pixels.",type:'integer',minimum:360,maximum:1600},height:{description:"Height of the target rectangle or viewport in pixels.",type:'integer',minimum:260,maximum:1200},port:{description:"Overlay loopback control-server TCP port; defaults to 43127.",type:'integer',minimum:1,maximum:65535},requestTimeoutMs:{description:"Timeout for Agent initialization/session requests in milliseconds.",type:'integer',minimum:100,maximum:300000},turnTimeoutMs:{description:"Maximum time for a complete Agent response in milliseconds.",type:'integer',minimum:100,maximum:86400000}}),async input=>{
    return changeConfig({...config,...input});
  },{toolVisible:false,outputSchema:outputSchemas.config});
  const creation={kind:{type:'string',enum:['chat','ask'],description:'Local session collection; defaults to chat. Background question workflows create ask sessions.'},id:{...string,minLength:1,description:'Optional caller-chosen local session ID; omitted generates a UUID.'},title:{...string,description:'Session display title; defaults to 新会话.'},cwd:{...string,description:'Absolute Agent working directory for this session; defaults to the configured directory.'},additionalDirectories:{type:'array',items:string,uniqueItems:true,description:'Additional absolute session roots. Requires the Agent additionalDirectories capability.'},makeCurrent:{type:'boolean',description:'Make the new session current; defaults to true.'},tools:{type:'array',description:'Explicit Overlay MCP command-name allowlist. Empty or omitted exposes no tools.',items:{type:'string',pattern:'^[a-zA-Z0-9_.-]+$'},uniqueItems:true}};
  register('acp.session.create','Create a local ACP session',object(creation),input=>{const session=create(input);return {sessionId:session.id,current,tools:session.tools};},{outputSchema:outputSchemas.created});
  // Setup can call the separately owned MCP plugin. Acknowledge first so no
  // script handler waits recursively on the host's command dispatcher.
  register('acp.session.connect','Connect and discover Agent session controls',idSchema,input=>{
    const session=get(input);idle(session);session.busy='connect';publish();
    defer(async()=>{try{await connect(session);}catch(error){session.connectionError=error.message;}finally{delete session.busy;publish();scheduleSave();}});
    return {sessionId:session.id,status:'accepted'};
  },{outputSchema:outputSchemas.operationAccepted});
  register('acp.session.configure','Change session title, roots and explicitly allowed Overlay tools',object({sessionId,kind:creation.kind,title:creation.title,cwd:creation.cwd,additionalDirectories:creation.additionalDirectories,tools:creation.tools}),input=>{
    const session=get(input);idle(session);
    if(session.archivedAt && input.kind==='chat')throw Error('请先恢复归档会话再修改分类');
    if(input.cwd!==undefined && !isAbsolute(input.cwd))throw new Error('工作目录必须是绝对路径');
    if(input.cwd!==undefined && input.cwd!==session.cwd && session.agentSessionId)throw new Error('已连接的会话不能更改主工作目录，请创建新会话');
    if(input.additionalDirectories?.some(path=>!isAbsolute(path)))throw new Error('附加目录必须是绝对路径');
    if(input.additionalDirectories?.length && session.agent && !offered(session.agent.agentCapabilities?.sessionCapabilities?.additionalDirectories))throw new Error('Agent 未声明附加目录能力');
    if(['cwd','additionalDirectories','tools'].some(key=>input[key]!==undefined && JSON.stringify(input[key])!==JSON.stringify(session[key])))connections.get(session.id)?.connection.close();
    for(const key of ['kind','title','cwd','additionalDirectories','tools'])if(input[key]!==undefined)session[key]=input[key];
    if(input.title!==undefined)session.customTitle=true;
    scheduleSave();publish();return {sessionId:session.id};
  },{outputSchema:outputSchemas.selected});
  register('acp.session.option.set','Set an Agent-provided option, model or legacy mode',object({sessionId,configId:{...string,description:'Agent configuration ID, or legacy:mode / legacy:model when no configOptions are offered.'},value:{type:['string','boolean'],description:'An exact advertised option value; boolean for boolean options.'}},['configId','value']),async input=>{
    const session=get(input);idle(session);const entry=connections.get(session.id);
    if(!entry || session.connection!=='ready')throw new Error('请先连接会话');
    session.busy='configure';publish();
    try{
      if(session.configOptions?.length){validateOption(session.configOptions,input.configId,input.value);applySessionState(session,await entry.connection.request('session/set_config_option',{sessionId:session.agentSessionId,configId:input.configId,value:input.value,...(typeof input.value==='boolean'?{type:'boolean'}:{})}));}
      else if(input.configId==='legacy:mode' && session.modes?.availableModes?.some(item=>item.id===input.value)){
        await entry.connection.request('session/set_mode',{sessionId:session.agentSessionId,modeId:input.value});session.modes.currentModeId=input.value;
      }else if(input.configId==='legacy:model' && session.models?.availableModels?.some(item=>item.modelId===input.value)){
        await entry.connection.request('session/set_model',{sessionId:session.agentSessionId,modelId:input.value});session.models.currentModelId=input.value;
      }else throw new Error('Agent 未提供此选项');
      return {sessionId:session.id};
    }finally{delete session.busy;publish();scheduleSave();}
  },{outputSchema:outputSchemas.selected});
  register('acp.session.disconnect','Release an idle Agent connection and retain local history',idSchema,async input=>{
    const session=get(input);return exclusive(session,'disconnect',async()=>{const entry=connections.get(session.id);
    if(entry && session.agentSessionId && offered(session.agent?.agentCapabilities?.sessionCapabilities?.close))await entry.connection.request('session/close',{sessionId:session.agentSessionId});
    entry?.connection.close();publish();return {sessionId:session.id};});
  },{outputSchema:outputSchemas.selected});
  register('acp.message.details','Read bounded tool details and a page of terminal output',object({sessionId,messageId:{...string,description:'Local tool message UUID.'},before:{type:'integer',minimum:0,description:'Exclusive UTF-16 output offset; omitted reads the latest output page.'},limit:{type:'integer',minimum:1,maximum:65536,description:'Maximum output characters returned; defaults to 16384.'}},['messageId']),input=>{
    const message=get(input).messages.find(item=>item.id===input.messageId);if(!message)throw new Error('消息不存在');
    const output=message.output ?? '',end=Math.min(input.before ?? output.length,output.length),start=Math.max(0,end-(input.limit ?? 16384));
    return {messageId:message.id,tool:message.tool ?? {},revision:message.revision ?? 0,output:output.slice(start,end),start,end,total:output.length,dropped:message.outputDropped ?? 0};
  },{outputSchema:outputSchemas.messageDetails});
  register('acp.tools.catalog','List eligible Overlay commands for explicit user selection',object(),async()=>{
    const commands=await call('overlay.commands.list');
    return {tools:commands.filter(command=>command.inputSchema && !command.inputMethod && command.toolVisible!==false && command.userAction!==false).map(({name,summary})=>({name,summary:summary ?? ''}))};
  },{toolVisible:false,outputSchema:outputSchemas.toolsCatalog});
  register('acp.provider.get','Inspect supported adapter-specific startup settings',object(),()=>providerSettings(config),{toolVisible:false,outputSchema:outputSchemas.provider});
  register('acp.provider.set','Set Codex adapter search and initial mode overrides for new sessions',object({webSearch:{type:'string',enum:['inherit','disabled','cached','live'],description:'Codex hosted search setting stored in CODEX_CONFIG. Provider support still applies; affects new sessions.'},initialMode:{type:'string',enum:['inherit','read-only','workspace-write','agent','agent-full-access'],description:'Initial Codex ACP mode stored in INITIAL_AGENT_MODE; affects new sessions.'}}),async input=>{await changeConfig(configureProvider(config,input));return providerSettings(config);},{toolVisible:false,outputSchema:outputSchemas.provider});
  register('acp.agent.authenticate','Use an advertised protocol authentication method',object({sessionId,methodId:{...string,description:'Agent-advertised authentication method ID; only agent/default method types are accepted.'}},['methodId']),async input=>{
    const session=get(input);return exclusive(session,'authenticate',async()=>{const entry=await getAgent(session),method=session.agent.authMethods?.find(item=>item.id===input.methodId);
      if(!method || (method.type && method.type!=='agent'))throw new Error('此登录方式不能通过 ACP authenticate 调用');
      await entry.connection.request('authenticate',{methodId:input.methodId},config.turnTimeoutMs);return {sessionId:session.id};});
  },{toolVisible:false,outputSchema:outputSchemas.selected});
  register('acp.agent.logout','Log out using the advertised ACP logout capability',idSchema,async input=>{
    const session=get(input);return exclusive(session,'logout',async()=>{const entry=await getAgent(session);
      if(!offered(session.agent.agentCapabilities?.auth?.logout))throw new Error('Agent 未提供退出登录能力');
      await entry.connection.request('logout',{});return {sessionId:session.id};});
  },{toolVisible:false,outputSchema:outputSchemas.selected});
  register('acp.agent.providers.list','Read Agent-advertised model provider endpoints',idSchema,async input=>{
    const session=get(input),entry=await getAgent(session);if(!offered(session.agent.agentCapabilities?.providers))throw new Error('Agent 未声明 providers 能力');
    return entry.connection.request('providers/list',{});
  },{toolVisible:false,outputSchema:outputSchemas.protocolResult});
  register('acp.agent.providers.set','Set an Agent-advertised provider endpoint',object({sessionId,providerId:{...string,description:'Provider ID from providers/list.'},apiType:{...string,description:'One of the provider supported wire protocol names.'},baseUrl:{...string,description:'Absolute HTTP(S) provider API endpoint.'},headers:{type:'object',additionalProperties:string,description:'Explicit API HTTP headers; supplied only by the user and never included in page state.'}},['providerId','apiType','baseUrl']),async input=>{
    const session=get(input);return exclusive(session,'provider',async()=>{
      const entry=await getAgent(session);if(!offered(session.agent.agentCapabilities?.providers))throw new Error('Agent 未声明 providers 能力');
      const response=await entry.connection.request('providers/list',{}),provider=response.providers?.find(item=>item.providerId===input.providerId);
      if(!provider || !provider.supported?.includes(input.apiType))throw new Error('Agent 未提供此供应商或 API 协议');
      if(!['http:','https:'].includes(new URL(input.baseUrl).protocol))throw new Error('API 地址必须使用 HTTP(S)');
      await entry.connection.request('providers/set',{providerId:input.providerId,apiType:input.apiType,baseUrl:input.baseUrl,...(input.headers?{headers:input.headers}:{})});return {sessionId:session.id};
    });
  },{toolVisible:false,outputSchema:outputSchemas.selected});
  register('acp.agent.providers.disable','Disable an optional Agent-advertised provider',object({sessionId,providerId:{...string,description:'Optional provider ID from providers/list; required providers cannot be disabled.'}},['providerId']),async input=>{
    const session=get(input);return exclusive(session,'provider',async()=>{
      const entry=await getAgent(session);if(!offered(session.agent.agentCapabilities?.providers))throw new Error('Agent 未声明 providers 能力');
      const response=await entry.connection.request('providers/list',{}),provider=response.providers?.find(item=>item.providerId===input.providerId);
      if(!provider || provider.required)throw new Error('不能禁用此供应商');
      await entry.connection.request('providers/disable',{providerId:input.providerId});return {sessionId:session.id};
    });
  },{toolVisible:false,outputSchema:outputSchemas.selected});
  register('acp.remote.list','List Agent-stored sessions with cursor pagination',object({sessionId,cwd:{...string,description:'Optional absolute working-directory filter; omitted lists all Agent sessions.'},cursor:{...string,description:'Opaque nextCursor from the previous Agent response.'}}),async input=>{
    const session=get(input),entry=await getAgent(session);
    if(!offered(session.agent.agentCapabilities?.sessionCapabilities?.list))throw new Error('Agent 未提供会话列表能力');
    return entry.connection.request('session/list',{...(input.cwd?{cwd:input.cwd}:{}),...(input.cursor?{cursor:input.cursor}:{})});
  },{toolVisible:false,outputSchema:outputSchemas.remoteList});
  register('acp.remote.open','Import a remote session and load its history on connection',object({agentSessionId:{...string,minLength:1,description:'Exact remote session ID returned by acp.remote.list.'},cwd:{...string,description:'Original absolute working directory of the remote session.'},title:creation.title,additionalDirectories:creation.additionalDirectories},['agentSessionId','cwd']),input=>{
    library.sync();const existing=library.get(store.findRemote(agentKey(config,input.cwd),input.agentSessionId));
    if(existing){current=existing.id;publish();scheduleSave();return {sessionId:existing.id};}
    const session=create(input);session.agentSessionId=input.agentSessionId;session.agentKey=agentKey(config,session.cwd);session.importHistory=true;publish();scheduleSave();return {sessionId:session.id};
  },{toolVisible:false,outputSchema:outputSchemas.selected});
  register('acp.session.fork','Fork a session when the Agent advertises the fork extension',idSchema,async input=>{
    const source=get(input);return exclusive(source,'fork',async()=>{const entry=connections.get(source.id);
    if(!entry || source.connection!=='ready' || !offered(source.agent?.agentCapabilities?.sessionCapabilities?.fork))throw new Error('请先连接支持分支的 Agent');
    const result=await entry.connection.request('session/fork',{sessionId:source.agentSessionId,cwd:source.cwd,mcpServers:entry.mcpServers ?? [],...(offered(source.agent.agentCapabilities?.sessionCapabilities?.additionalDirectories)?{additionalDirectories:source.additionalDirectories}:{})});
    if(typeof result.sessionId!=='string')throw new Error('Agent 未返回分支会话 ID');
    const session=create({title:source.title+' · 分支',cwd:source.cwd,additionalDirectories:source.additionalDirectories,tools:source.tools});
    session.messages=structuredClone(source.messages);session.messageCount=session.messages.length;session.agentSessionId=result.sessionId;session.agentKey=source.agentKey;session.agent=source.agent;applySessionState(session,result);publish();scheduleSave();return {sessionId:session.id};});
  },{outputSchema:outputSchemas.selected});
  register('acp.session.steer','Append instructions during a turn when the Agent advertises steering',object({sessionId,text:{...string,pattern:'\\S',description:'Additional user instructions for the currently running Agent turn.'}},['text']),async input=>{
    const session=get(input),entry=connections.get(session.id);
    if(session.status!=='running' || !entry || session.agent?._meta?.steering?.supported!==true)throw new Error('当前 Agent 不支持在此时追加指令');
    await entry.connection.request('_session/steering',{sessionId:session.agentSessionId,prompt:[{type:'text',text:input.text}]});add(session,'user',input.text,{turnId:session.turn.id});return {sessionId:session.id};
  },{outputSchema:outputSchemas.selected});
  register('acp.session.list','List a bounded page from the chat or Ask collection',listSchema,input=>metadata(input),{outputSchema:outputSchemas.state});
  register('acp.ask.settings.get','Read local Ask archiving and deletion policy',object(),()=>library.policy,{toolVisible:false,outputSchema:{...policySchema,required:Object.keys(policySchema.properties)}});
  register('acp.ask.settings.set','Configure periodic local Ask archiving and deletion',policySchema,async input=>{
    const next=validatePolicy({...library.policy,...input});await enqueueWrite('ask-policy.json',next);library.policy=next;library.schedule(report,publish,1000);return next;
  },{toolVisible:false,outputSchema:{...policySchema,required:Object.keys(policySchema.properties)}});
  register('acp.ask.cleanup','Run one bounded batch of configured local Ask maintenance',object(),async()=>{
    const result=await library.cleanup();publish();if(result.hasMore)library.schedule(report,publish,1000);return result;
  },{toolVisible:false,outputSchema:cleanupSchema});
  register('acp.session.archive','Archive or restore an idle Ask session without deleting Agent history',object({sessionId,archived:{type:'boolean',description:'True archives locally; false restores to the active Ask list.'}},['sessionId','archived']),async input=>{
    const result=await library.archive(get(input),input.archived);publish();return result;
  },{outputSchema:{type:'object',properties:{sessionId,archived:{type:'boolean',description:'Current local archive state.'}},required:['sessionId','archived'],additionalProperties:false}});
  register('acp.session.current.get','Read current session',object(),()=>({sessionId:current}),{outputSchema:outputSchemas.selected});
  register('acp.session.current.set','Select current session',object({sessionId:{...string,description:"Local ACP session ID; when omitted use the current session."}},['sessionId']),input=>{current=get(input).id;scheduleSave();publish();return {sessionId:current};},{outputSchema:outputSchemas.selected});
  register('acp.session.history','Read a page of messages (before is an exclusive index)',object({sessionId:{...string,description:"Local ACP session ID; when omitted use the current session."},before:{description:"Exclusive message index ending this history page; omitted means the end of the session.",type:'integer',minimum:0},limit:{description:"Maximum number of entries to return.",type:'integer',minimum:1,maximum:200}}),input=>{
    const session=get(input),end=Math.min(input.before ?? session.messages.length,session.messages.length),start=Math.max(0,end-(input.limit ?? 50));
    return {sessionId:session.id,start,total:session.messages.length,messages:session.messages.slice(start,end).map(briefMessage)};
  },{outputSchema:outputSchemas.history});
  register('acp.turn.status','Read the latest accepted turn',idSchema,input=>({sessionId:get(input).id,turn:get(input).turn}),{outputSchema:outputSchemas.turnStatus});
  const startPrompt=input=>{
    const text=input.text ?? input.content ?? '',attachments=input.attachments ?? [];
    if(typeof text!=='string' || (!text.trim() && !attachments.length))throw new Error('text or an attachment is required');
    if(input.newSession && input.sessionId)throw new Error('newSession and sessionId are mutually exclusive');
    const session=input.newSession?create(input):get(input);
    if(session.archivedAt)throw Error('请先恢复归档会话');
    if(session.status==='running' || session.busy)throw new Error('ACP session is busy');
    if(attachments.length>8 || JSON.stringify(attachments).length>18*1024*1024)throw new Error('附件过大：每轮最多 8 个，总计 12 MiB 解码数据');
    workflow.prepare(session,input);
    if(session.workflow?.delivery.replySteps && !session.tools.includes('acp.interaction.request')){session.tools.push('acp.interaction.request');connections.get(session.id)?.connection.close();connections.delete(session.id);}
    session.status='running';const turn={id:randomUUID(),status:'running',startedAt:Date.now()};session.turn=turn;
    add(session,'user',text+(attachments.length?'\n\n附件：'+attachments.map(item=>item.name).join('、'):''),{turnId:turn.id});publish();scheduleSave();
    // Return before any Agent or host round trip; no nested script command invocation.
    defer(async()=>{
      try {
        await workflow.revoke(session);
        const materialized=await materializeAttachments(attachments,call);
        await workflow.snapshot(session,text,materialized);
        await persist();
        await workflow.deliver(session,'running');
        if(turn.cancelRequested)throw new Error('Turn cancelled');
        const connection=await connect(session);
        if(turn.cancelRequested)throw new Error('Turn cancelled');
        const capabilities=session.agent?.agentCapabilities?.promptCapabilities ?? {};
        const prompt=text.trim()?[{type:'text',text}]:[];
        for(const item of materialized){
          if(item.kind==='link'){if(!item.uri || !/^[a-z][a-z0-9+.-]*:/i.test(item.uri))throw new Error('资源链接需要有效的绝对 URI');prompt.push({type:'resource_link',uri:item.uri,name:item.name,...(item.mimeType?{mimeType:item.mimeType}:{})});}
          else if(item.kind==='text'){
            if(item.asPrompt){if(typeof item.text!=='string')throw Error('文本附件缺少内容');prompt.push({type:'text',text:item.text});continue;}
            if(!capabilities.embeddedContext)throw new Error('Agent 不支持内嵌文本附件');
            if(typeof item.text!=='string')throw new Error('文本附件缺少内容');
            prompt.push({type:'resource',resource:{uri:item.uri || 'attachment:///'+encodeURIComponent(item.name),mimeType:item.mimeType || 'text/plain',text:item.text}});
          }else{
            if(!['image','audio'].includes(item.kind) || !capabilities[item.kind])throw new Error('Agent 不支持此附件类型');
            if(!item.mimeType?.startsWith(item.kind+'/') || typeof item.data!=='string' || !/^[A-Za-z0-9+/]*={0,2}$/.test(item.data))throw new Error('附件编码或 MIME 类型无效');
            prompt.push({type:item.kind,mimeType:item.mimeType,data:item.data});
          }
        }
        const result=await connection.request('session/prompt',{sessionId:session.agentSessionId,prompt},config.turnTimeoutMs);
        turn.status=turn.cancelRequested || result?.stopReason==='cancelled'?'cancelled':'completed';turn.stopReason=result?.stopReason;
      } catch(error) {
        turn.status=turn.cancelRequested?'cancelled':'error';turn.error=error.message;
        if(!turn.cancelRequested)add(session,'system',error.message,{turnId:turn.id});
      } finally {
        clearTimeout(turn.cancelTimer);delete turn.cancelTimer;
        if(stopped)turn.status='interrupted';
        turn.finishedAt=Date.now();clearPermissions(session);flush();
        if(!stopped){try{await workflow.finish(session);}catch(error){turn.deliveryStatus='error';turn.deliveryError=error.message;}}
        session.status=turn.status==='error'?'error':'idle';session.updatedAt=Date.now();publish();scheduleSave();
      }
    });
    return {sessionId:session.id,turnId:turn.id,status:'accepted'};
  };
  register('acp.prompt','Accept a prompt immediately; query acp.turn.status for completion',{
    ...object({...creation,sessionId,delivery:{...deliverySchema,description:'Caller-owned result/status and continuation command templates; persisted on the session.'},expectedTurnId:{type:'string',description:'Require the latest local turn ID to match before continuing; stale callbacks fail.'},text:{...string,pattern:'\\S',description:'Prompt text controlled by the caller; must contain a non-whitespace character.'},content:{...string,pattern:'\\S',description:'Alias for text; ignored when text is provided.'},attachments:{type:'array',maxItems:8,description:'User-selected prompt attachments. Image, audio and embedded text require the Agent corresponding prompt capability.',items:object({kind:{type:'string',enum:['image','audio','text','link'],description:'Attachment content kind.'},name:{...string,description:'Attachment display name.'},mimeType:{...string,description:'MIME type of attached content.'},bufferId:{type:'integer',minimum:1,description:'Shared buffer ID read in bounded chunks; cannot be combined with inline text/data.'},consumeBuffer:{type:'boolean',description:'Release a supplied buffer after copying it, including on failure.'},asPrompt:{type:'boolean',description:'Send text as ordinary ACP text blocks instead of embedded resources.'},data:{...string,maxLength:12000000,description:'Base64 image or audio bytes.'},text:{...string,maxLength:1000000,description:'Embedded text file content.'},uri:{...string,description:'Absolute resource URI for a link or embedded text resource.'}},['kind','name'])},newSession:{type:'boolean',description:'Create a session before prompting; cannot be combined with sessionId.'}}),
    anyOf:[{required:['text']},{required:['content']},{required:['attachments'],properties:{attachments:{type:'array',minItems:1,items:{type:'object'},description:'At least one attachment when no text is supplied.'}}}],
    not:{required:['newSession','sessionId'],properties:{newSession:{const:true,description:'New-session creation cannot address an existing sessionId.'}}}
  },startPrompt,{outputSchema:outputSchemas.accepted});
  register('acp.interaction.request','Stage a necessary clarification or optional follow-up questions for the caller-bound destination; then finish the answer without waiting',interactionSchema,input=>workflow.request(input),{outputSchema:{type:'object',properties:{accepted:{type:'boolean',description:'Interaction has been queued for this turn.'},instruction:{type:'string',description:'How the Agent should finish the current turn.'}},required:['accepted','instruction'],additionalProperties:false}});
  const guardedId=object({sessionId,expectedTurnId:{type:'string',description:'Require the current turn ID; reject stale controls.'}});
  const guard=input=>{const session=get(input);if(input.expectedTurnId!==undefined&&session.turn?.id!==input.expectedTurnId)throw Error('此操作对应旧回复');return session;};
  register('acp.turn.retry','Retry the latest failed/interrupted input snapshot in the same session',guardedId,async input=>{const session=guard(input);idle(session);if(!['error','interrupted','cancelled'].includes(session.turn?.status))throw Error('Only failed or interrupted turns can be retried');session.busy='retry';try{const request=await workflow.retry(session);delete session.busy;return startPrompt(request);}finally{delete session.busy;publish();scheduleSave();}},{outputSchema:outputSchemas.accepted});
  register('acp.delivery.retry','Redeliver the latest finished answer without rerunning the Agent',guardedId,input=>{const session=guard(input);idle(session);if(!session.turn)throw Error('No answer to deliver');session.busy='delivery';defer(async()=>{try{let interaction=null;if(session.turn.interactionId)interaction=await call('command-templates.action.resolve',{id:session.turn.interactionId});await workflow.deliver(session,interaction?'waiting':session.turn.status,{interaction,final:true});}catch(error){session.turn.deliveryError=error.message;}finally{delete session.busy;publish();scheduleSave();}});return {sessionId:session.id,status:'accepted'};},{outputSchema:outputSchemas.operationAccepted});
  register('acp.session.cancel','Cancel a running turn',guardedId,input=>{
    const session=guard(input),entry=connections.get(session.id);
    if(session.status!=='running')return {sessionId:session.id,canceled:false};
    session.turn.cancelRequested=true;clearPermissions(session);
    if(entry && session.agentSessionId && !entry.connection.closed)entry.connection.notify('session/cancel',{sessionId:session.agentSessionId});
    // A broken Agent must not keep the session busy indefinitely after cancel.
    clearTimeout(session.turn.cancelTimer);
    const timer=setTimeout(()=>entry?.connection.close(new Error('Agent did not finish cancellation')),3000);
    Object.defineProperty(session.turn,'cancelTimer',{value:timer,writable:true,configurable:true,enumerable:false});
    publish();return {sessionId:session.id,canceled:true};
  },{outputSchema:outputSchemas.cancelled});
  register('acp.permission.respond','Answer a pending permission request',{
    ...object({requestId:{...string,minLength:1,description:'Pending permission request ID supplied by the ACP page state.'},outcome:{enum:['selected','cancelled'],description:'selected chooses optionId; cancelled denies the request. Defaults to selected.'},optionId:{...string,minLength:1,description:'One of the option IDs offered by the Agent; required unless cancelled.'}},['requestId']),
    anyOf:[{required:['outcome'],properties:{outcome:{const:'cancelled',description:'Cancellation requires no optionId.'}}},{required:['optionId']}]
  },input=>{
    const item=permissions.get(input.requestId);if(!item)throw new Error('permission request not found');
    const cancelled=input.outcome==='cancelled';
    if(!cancelled && !(item.params.options ?? []).some(option=>option.optionId===input.optionId))throw new Error('optionId is not an offered permission option');
    item.request.reply({outcome:cancelled?{outcome:'cancelled'}:{outcome:'selected',optionId:input.optionId}});permissions.delete(input.requestId);if(item.actionId)void call('command-templates.action.revoke',{id:item.actionId}).catch(()=>{});publish();return {requestId:input.requestId};
  },{outputSchema:outputSchemas.permissionAnswered});
  register('acp.session.delete','Delete an idle local session, optionally also delete Agent history',object({sessionId:{...string,description:"Local ACP session ID."},remote:{type:'boolean',description:'Also permanently delete remote Agent history when the Agent advertises delete; defaults to false.'}},['sessionId']),async input=>{
    const session=get(input);return exclusive(session,'delete',async()=>{
    if(input.remote && session.agentSessionId){const entry=await getAgent(session);if(!offered(session.agent?.agentCapabilities?.sessionCapabilities?.delete))throw new Error('Agent 不支持删除远端会话');await entry.connection.request('session/delete',{sessionId:session.agentSessionId});}
    await removeLocal(session);publish();return {current};});
  },{outputSchema:outputSchemas.deleted});
  register('acp.page.show','Show and focus the ACP page',object({focus:{description:"Whether showing the ACP page also gives it keyboard focus; defaults to true.",type:'boolean'}}),async input=>{await ensurePage();await call('overlay.view.update',{view,visible:true,interactive:true});visible=true;if(input.focus!==false)await call('overlay.focus.set',{view});publish();return {page,view,visible};},{outputSchema:outputSchemas.shown});
  register('acp.page.hide','Hide the ACP page',object(),async()=>{if(view)await call('overlay.view.update',{view,visible:false});visible=false;publish();return {visible};},{outputSchema:outputSchemas.hidden});
  register('acp.page.ready','Read page metadata after load',object(),()=>{pageReady=Boolean(page);return metadata();},{userAction:false,toolVisible:false,outputSchema:outputSchemas.state});
  await call('overlay.plugin.settings.register',{url:'ovl-plugin://acp/options.html'});
  const idleTimer=setInterval(()=>{if(!stopped)void persist().catch(report);},60000);idleTimer.unref?.();
  defer(async()=>{
    let cursor='';
    for(;;){const batch=store.interrupted(cursor);if(!batch.length || stopped)break;
      for(const {id} of batch){cursor=id;const session=library.get(id);await workflow.recover(session);delete session.recoverPending;store.update(session);}
      await persist();await new Promise(resolve=>setImmediate(resolve));
    }
    library.schedule(report,publish,1000);
  });
  return async()=>{
    stopped=true;clearTimeout(persistTimer);clearTimeout(publishTimer);clearInterval(idleTimer);await library.stop();
    for(const session of sessions.values()){clearPermissions(session);clearTimeout(session.turn?.cancelTimer);if(session.status==='running'){session.status='idle';session.turn.status='interrupted';session.recoverPending=true;}}
    for(const entry of connections.values())entry.connection.close();connections.clear();
    await Promise.allSettled([...runningTasks]);await persist();await writeQueue;await store.close();
  };
}
