// Shared settings UI for the conversation drawer and standalone plugin page.
import {choice,closeChoice} from './choice.js';
export const el=(tag,text,cls)=>{const node=document.createElement(tag);if(text!==undefined)node.textContent=text;if(cls)node.className=cls;return node;};
const hint=text=>el('p',text,'hint');
const input=(value='',type='text')=>{const node=el('input');node.type=type;node.value=value;return node;};
const area=value=>{const node=el('textarea');node.rows=3;node.value=value ?? '';return node;};
let fieldId=0;
const field=(parent,label,control,description)=>{const row=el('label',undefined,'field');control.setAttribute('aria-label',label);row.append(el('span',label,'field-title'),control);if(description){const note=hint(description);note.id='field-hint-'+(++fieldId);control.setAttribute('aria-describedby',note.id);row.append(note);}parent.append(row);return control;};
const select=choice;
const available=value=>value!==undefined && value!==null && value!==false;
const values=option=>(option.options ?? []).flatMap(item=>item.options ?? [item]);
const readable=value=>typeof value==='string'?value:JSON.stringify(value,null,2);
export function action(parent,label,handler,report,cls=''){
  const button=el('button',label,cls);button.type='button';button.onclick=async()=>{button.disabled=true;try{await handler();}catch(error){report(error.message ?? String(error));}finally{button.disabled=false;}};parent.append(button);return button;
}
export async function mountStartup(root,call,report){
  const [config,provider]=await Promise.all([call('acp.config.get'),call('acp.provider.get')]);
  root.replaceChildren(el('h3','Agent 启动配置'),hint('保存会断开空闲连接。更换 Agent、环境变量或搜索策略后，请新建会话；不会改写旧会话的上下文。'));
  const command=field(root,'可执行文件',input(config.command),'直接启动此文件，不经过 shell。Agent 在连接或首次提问时自动启动。');
  const args=field(root,'启动参数（每行一个）',area(config.args.join('\n')));
  const cwd=field(root,'新会话默认工作目录',input(config.cwd),'使用绝对路径。CODEX_HOME 是配置目录，与这里的项目工作目录不同。');
  let search,mode;
  if(provider.kind==='codex'){
    root.append(el('h3','Codex Adapter'));
    search=field(root,'网页搜索',select([{value:'inherit',name:'继承 Codex 配置'},{value:'disabled',name:'关闭'},{value:'cached',name:'缓存搜索（cached）'},{value:'live',name:'实时搜索（live）'}],provider.webSearch),`配置目录：${provider.home || 'Agent 默认目录'}；文件中的 web_search：${provider.fileWebSearch ?? '未读取到'}。这是模型服务端搜索功能，是否可用取决于模型供应商；开启不保证 DeepSeek 提供此工具。`);
    mode=field(root,'新会话初始权限模式',select([{value:'inherit',name:'Adapter 默认模式'},{value:'read-only',name:'只读'},{value:'workspace-write',name:'工作区写入，用户审批'},{value:'agent',name:'工作区写入，自动审批'},{value:'agent-full-access',name:'完全访问（无沙箱）'}],provider.initialMode),'已有会话请使用「会话」中的 Agent 模式选项。完全访问会扩大文件和命令权限，请按实际需要选择。');
    root.append(hint('命令访问网络与网页搜索不同。当前 Codex adapter 的沙箱由会话模式控制；插件不提供会被 adapter 覆盖的虚假“命令联网”开关。'));
  }
  const envDetails=el('details');envDetails.append(el('summary','环境变量（API Key、CODEX_HOME 等）'));root.append(envDetails);
  envDetails.append(hint('环境变量保存在本地插件配置中。敏感值默认隐藏；其他环境变量会与宿主环境合并。'));
  const envList=el('div');envDetails.append(envList);let showSecrets=false;
  const addEnv=(name='',value='')=>{
    const row=el('div',undefined,'env-row'),key=input(name),val=input(value,/key|token|secret|password|config/i.test(name)?'password':'text');key.placeholder='NAME';key.setAttribute('aria-label','环境变量名');val.placeholder='value';val.setAttribute('aria-label','环境变量值');
    key.oninput=()=>{val.type=!showSecrets && /key|token|secret|password|config/i.test(key.value)?'password':'text';};
    row.append(key,val);action(row,'×',()=>row.remove(),report,'quiet');envList.append(row);
  };
  for(const [key,value] of Object.entries(config.env))addEnv(key,value);
  const envActions=el('div',undefined,'actions');envDetails.append(envActions);action(envActions,'添加变量',()=>addEnv(),report,'quiet');
  action(envActions,'显示 / 隐藏敏感值',()=>{showSecrets=!showSecrets;for(const row of envList.children){const [key,val]=row.querySelectorAll('input');val.type=!showSecrets && /key|token|secret|password|config/i.test(key.value)?'password':'text';}},report,'quiet');
  const advanced=el('details');advanced.append(el('summary','视图尺寸、连接与超时'));root.append(advanced);
  const width=field(advanced,'面板初始宽度（px）',input(config.width,'number'));width.min=360;width.max=1600;
  const height=field(advanced,'面板初始高度（px）',input(config.height,'number'));height.min=260;height.max=1200;
  const port=field(advanced,'Overlay 控制端口',input(config.port ?? 43127,'number'));port.min=1;port.max=65535;
  const request=field(advanced,'初始化 / 设置超时（秒）',input(config.requestTimeoutMs/1000,'number'));request.min=.1;request.max=300;
  const turn=field(advanced,'单轮最长等待（秒）',input(config.turnTimeoutMs/1000,'number'));turn.min=.1;turn.max=86400;
  const actions=el('div',undefined,'actions');root.append(actions);
  action(actions,'保存启动设置',async()=>{
    if(!command.value.trim())throw new Error('请填写 Agent 可执行文件');
    for(const control of [width,height,port,request,turn])if(!control.reportValidity())return;
    const env={};for(const row of envList.children){const [key,val]=row.querySelectorAll('input');if(!/^[A-Za-z_][A-Za-z0-9_]*$/.test(key.value.trim()))throw new Error('环境变量名无效');if(Object.hasOwn(env,key.value.trim()))throw new Error('环境变量重复：'+key.value.trim());env[key.value.trim()]=val.value;}
    if(search && /codex-acp/i.test(command.value+' '+args.value)){
      let overrides;try{overrides=JSON.parse(env.CODEX_CONFIG || '{}');}catch{throw new Error('CODEX_CONFIG 必须是有效的 JSON 对象');}
      if(!overrides || Array.isArray(overrides) || typeof overrides!=='object')throw new Error('CODEX_CONFIG 必须是 JSON 对象');
      if(search.value==='inherit')delete overrides.web_search;else overrides.web_search=search.value;
      if(mode.value==='inherit')delete env.INITIAL_AGENT_MODE;else env.INITIAL_AGENT_MODE=mode.value;
      env.CODEX_CONFIG=JSON.stringify(overrides);
    }
    await call('acp.config.set',{command:command.value.trim(),args:args.value.split(/\r?\n/).filter(Boolean),cwd:cwd.value.trim(),env,width:Number(width.value),height:Number(height.value),port:Number(port.value),requestTimeoutMs:Number(request.value)*1000,turnTimeoutMs:Number(turn.value)*1000});
    report('已保存。新会话使用这些启动设置；尺寸在下次创建面板时生效。');
  },report);
}

export async function mountAskSettings(root,call,report){
  const policy=await call('acp.ask.settings.get');
  root.replaceChildren(el('h3','Ask 会话管理'),hint('Ask 与普通会话分开保存和分页展示。归档保留历史，可恢复；删除只清理本地记录与附件缓存，不删除 Agent 自己保存的远端历史。运行中、待确认及当前选中的会话不会自动整理。'));
  const enabled=input('','checkbox');enabled.checked=policy.enabled;field(root,'定期整理 Ask 会话',enabled);
  const controls={};
  for(const [key,label,description,max] of [
    ['archiveAfterDays','闲置多少天后归档','0 表示不按时间归档。',3650],
    ['maxActive','最多保留多少个活跃 Ask','超出后归档较早的空闲会话；0 表示不按数量归档。',100000],
    ['deleteAfterDays','归档多少天后永久删除','默认 0，不自动删除；修改为正数后会永久清理到期的本地历史。',3650],
    ['maxArchived','最多保留多少个 Ask 归档','默认 0，不限制；设为正数后会永久删除超出的旧归档。',1000000],
    ['intervalMinutes','检查间隔（分钟）','每批最多处理 50 个，会分批完成，不阻塞整个会话列表。',10080],
  ]){const control=input(policy[key],'number');control.min=key==='intervalMinutes'?1:0;control.max=max;control.step=1;controls[key]=field(root,label,control,description);}
  const actions=el('div',undefined,'actions');root.append(actions);
  action(actions,'保存 Ask 管理设置',async()=>{
    for(const control of Object.values(controls))if(!control.reportValidity())return;
    await call('acp.ask.settings.set',{enabled:enabled.checked,...Object.fromEntries(Object.entries(controls).map(([key,control])=>[key,Number(control.value)]))});report('Ask 管理设置已保存。');
  },report);
  action(actions,'按已保存规则立即整理',async()=>{
    const result=await call('acp.ask.cleanup');report(`本批归档 ${result.archived} 个，删除 ${result.deleted} 个，保护 ${result.skipped} 个。${result.hasMore?'仍有会话待整理，可再次点击继续。':''}`);
  },report,'quiet');
}

export class SettingsPanel {
  constructor(call,onError){
    this.call=call;this.onError=onError;this.dialog=document.getElementById('drawer');this.root=document.getElementById('drawer-content');this.status=document.getElementById('drawer-status');this.tab='session';this.state={};this.token=0;
    document.getElementById('drawer-close').onclick=()=>this.dialog.close();
    this.dialog.addEventListener('close',()=>{this.token++;clearTimeout(this.detailTimer);this.detail=null;});
    for(const button of document.querySelectorAll('[data-tab]'))button.onclick=()=>this.open(button.dataset.tab);
  }
  report=text=>{this.status.textContent=text;};
  async open(tab='session'){
    closeChoice();
    this.tab=tab;this.token++;this.detail=null;clearTimeout(this.detailTimer);this.status.textContent='';this.signature='';this.root.replaceChildren();
    document.getElementById('tabs').hidden=!['session','startup','ask','capabilities'].includes(tab);
    document.getElementById('drawer-title').textContent=({remote:'Agent 历史',details:'工具详情',resource:'添加资源链接',providers:'Agent 供应商配置'})[tab] || 'ACP 设置';
    for(const button of document.querySelectorAll('[data-tab]'))button.classList.toggle('selected',button.dataset.tab===tab);
    if(!this.dialog.open)this.dialog.showModal();
    const token=this.token;
    try{if(tab==='startup'){const container=el('div');this.root.append(container);await mountStartup(container,this.call,text=>{if(token===this.token)this.report(text);});}else if(tab==='ask'){const container=el('div');this.root.append(container);await mountAskSettings(container,this.call,text=>{if(token===this.token)this.report(text);});}else if(tab==='remote')await this.remote();else this.render(true);}catch(error){if(token===this.token)this.report(error.message);}
  }
  update(state){this.state=state;if(this.dialog.open && ['session','capabilities'].includes(this.tab))this.render();}
  render(force=false){
    const s=this.state.session,signature=JSON.stringify([this.tab,s?.id,s?.connection,s?.busy,s?.status,s?.connectionError,s?.configOptions,s?.modes,s?.models,s?.agent,s?.authStatus,s?.subagents]);
    if(signature===this.signature && !force)return;this.signature=signature;
    if(this.tab==='capabilities'){this.renderCapabilities();return;}
    if(this.tab!=='session')return;
    // Dynamic Agent options are isolated from editable session fields. Receiving
    // a usage/plan/config notification must not discard an unfinished form.
    if(this.formSession!==s?.id || !this.root.querySelector('#agent-options')){
      this.root.replaceChildren();this.formSession=s?.id;
      if(!s){this.root.append(hint('先新建会话，然后连接 Agent 获取它实际提供的设置。'));action(this.root,'新会话',()=>this.call('acp.session.create',{}),this.report);return;}
      const dynamic=el('section');dynamic.id='agent-options';this.root.append(dynamic);
      this.renderSessionForm(s);
    }
    const dynamic=this.root.querySelector('#agent-options');if(!dynamic)return;dynamic.replaceChildren(el('h3','Agent 会话设置'));
    const rootsControl=this.root.querySelector('[data-roots]');if(rootsControl)rootsControl.disabled=Boolean(s.agent && !available(s.agent.agentCapabilities?.sessionCapabilities?.additionalDirectories));
    const cwdControl=this.root.querySelector('[data-cwd]');if(cwdControl)cwdControl.disabled=Boolean(s.agentSessionId);
    const forkButton=this.root.querySelector('[data-fork]');if(forkButton)forkButton.disabled=s.connection!=='ready' || !available(s.agent?.agentCapabilities?.sessionCapabilities?.fork);
    if(s.connectionError)dynamic.append(el('p',s.connectionError,'notice'));
    if(s.connection!=='ready'){
      action(dynamic,s.busy?'连接中…':'连接并读取选项',()=>this.call('acp.session.connect',{sessionId:s.id}),this.report).disabled=Boolean(s.busy || s.status==='running');
      dynamic.append(hint('选项由 Agent 返回，不同 Agent 可以有不同的模型、推理强度和权限设置。'));
    }
    let options=s.configOptions ?? [];
    if(!options.length){
      options=[];
      if(s.modes?.availableModes)options.push({id:'legacy:mode',name:'权限 / 会话模式',type:'select',currentValue:s.modes.currentModeId,options:s.modes.availableModes.map(item=>({...item,value:item.id}))});
      if(s.models?.availableModels)options.push({id:'legacy:model',name:'模型',type:'select',currentValue:s.models.currentModelId,options:s.models.availableModels.map(item=>({value:item.modelId,name:item.name ?? item.modelId,description:item.description}))});
    }
    for(const option of options){
      let control;
      if(option.type==='select'){
        control=choice(option.options ?? [],option.currentValue);
      }else if(option.type==='boolean'){control=input('','checkbox');control.checked=Boolean(option.currentValue);}
      else {dynamic.append(el('p',`${option.name || option.id}：客户端尚不支持 ${option.type} 类型`,'notice'));continue;}
      control.dataset.configId=option.id;control.disabled=s.connection!=='ready' || Boolean(s.busy) || s.status==='running';
      const label=field(dynamic,option.name || option.id,control,option.description);
      const selectedHint=hint(values(option).find(item=>item.value===option.currentValue)?.description || '');label.parentElement.append(selectedHint);
      control.onchange=async()=>{control.disabled=true;try{await this.call('acp.session.option.set',{sessionId:s.id,configId:option.id,value:option.type==='boolean'?control.checked:control.value});this.report('会话选项已更新。');}catch(error){this.report(error.message);this.signature='';this.render();}};
    }
    if(s.connection==='ready' && !options.length)dynamic.append(hint('此 Agent 没有返回可修改的会话选项。可检查「Agent 启动」环境变量和「能力」说明。'));
    dynamic.append(hint('文件读写、执行命令和命令联网由 Agent 的模式 / 沙箱决定。附加目录扩展工作根目录，不会自动解除 Agent 的权限限制。'));
  }
  renderSessionForm(s){
    const form=el('section',undefined,'section');this.root.append(form);form.append(el('h3','会话与工作目录'));
    const title=field(form,'会话名称',input(s.title)),cwd=field(form,'主工作目录',input(s.cwd),'已建立的 Agent 会话不能更换主目录；如需更换，请新建会话。');cwd.disabled=Boolean(s.agentSessionId);cwd.dataset.cwd='';
    const kind=field(form,'会话分类',select([{value:'chat',name:'普通会话'},{value:'ask',name:'Ask 问答'}],s.kind ?? 'chat'));kind.disabled=Boolean(s.archivedAt);
    const roots=field(form,'附加目录（每行一个绝对路径）',area((s.additionalDirectories ?? []).join('\n')),'连接后按 Agent 的 additionalDirectories 能力检查。保存目录或工具选择后，下次连接会重新加载会话。');
    roots.disabled=Boolean(s.agent && !available(s.agent.agentCapabilities?.sessionCapabilities?.additionalDirectories));roots.dataset.roots='';
    let chosen=new Set(s.tools ?? []);const tools=el('section');form.append(tools);tools.append(el('h3','Overlay 工具'));
    const count=hint(`已选择 ${chosen.size} 个命令；默认不向 Agent 提供任何命令。`);tools.append(count);
    action(tools,'选择工具',async()=>{
      const catalog=await this.call('acp.tools.catalog');const picker=el('div',undefined,'tool-picker'),search=input();search.placeholder='搜索命令或说明';search.setAttribute('aria-label','搜索 Overlay 工具');
      const rows=[];for(const tool of catalog.tools){const label=el('label',undefined,'check-row'),check=input('','checkbox');check.checked=chosen.has(tool.name);const text=el('span',tool.name+'\n'+tool.summary);label.append(check,text);picker.append(label);check.onchange=()=>{if(check.checked)chosen.add(tool.name);else chosen.delete(tool.name);count.textContent=`已选择 ${chosen.size} 个命令。`};rows.push([label,(tool.name+' '+tool.summary).toLowerCase()]);}
      const known=new Set(catalog.tools.map(tool=>tool.name));for(const name of chosen)if(!known.has(name)){const label=el('label',undefined,'check-row'),check=input('','checkbox');check.checked=true;label.append(check,el('span',name+'（当前不可用）'));picker.append(label);check.onchange=()=>{if(check.checked)chosen.add(name);else chosen.delete(name);};}
      search.oninput=()=>{for(const [row,text] of rows)row.hidden=!text.includes(search.value.toLowerCase());};tools.querySelector('.tool-picker')?.remove();tools.querySelector('input')?.remove();tools.append(search,picker);
    },this.report,'quiet');
    const actions=el('div',undefined,'actions');form.append(actions);
    action(actions,'保存会话设置',async()=>{await this.call('acp.session.configure',{sessionId:s.id,kind:kind.value,title:title.value.trim() || '新会话',cwd:cwd.value.trim(),additionalDirectories:roots.value.split(/\r?\n/).map(x=>x.trim()).filter(Boolean),tools:[...chosen]});this.report('会话设置已保存。');},this.report);
    const lifecycle=el('div',undefined,'actions');this.root.append(lifecycle);
    action(lifecycle,'断开连接',()=>this.call('acp.session.disconnect',{sessionId:s.id}),this.report,'quiet');
    const fork=action(lifecycle,'分支会话',()=>this.call('acp.session.fork',{sessionId:s.id}),this.report,'quiet');fork.dataset.fork='';fork.disabled=!available(s.agent?.agentCapabilities?.sessionCapabilities?.fork);
    action(lifecycle,'删除…',()=>{
      this.root.replaceChildren(el('h3','删除当前会话'),hint('删除本地记录会移除本插件保存的消息。默认不会删除 Agent 自己保存的历史。'));
      const remote=field(this.root,'同时删除 Agent 远端历史',input('','checkbox'));remote.disabled=!available(this.state.session?.agent?.agentCapabilities?.sessionCapabilities?.delete);
      action(this.root,'确认删除 '+s.title,async()=>{await this.call('acp.session.delete',{sessionId:s.id,remote:remote.checked});this.dialog.close();},this.report,'danger');
    },this.report,'quiet danger');
  }
  renderCapabilities(){
    const s=this.state.session,agent=s?.agent,c=agent?.agentCapabilities ?? {};
    this.root.replaceChildren(el('h3',agent?.agentInfo?.title || agent?.agentInfo?.name || '尚未发现 Agent'),hint(agent?`协议 ${agent.protocolVersion} · ${agent.agentInfo?.version || ''}`:'连接 Agent 后显示协商结果。未提供的能力不会伪装成可用开关。'));
    const rows=[['动态会话设置',Boolean(s?.configOptions?.length),'所有 Agent 返回的 select / boolean 选项显示在「会话」；也兼容旧模式和模型选项。'],['恢复历史',c.loadSession || available(c.sessionCapabilities?.resume),'本地会话连接时自动恢复；Agent 历史可手动导入。'],['Agent 历史列表',available(c.sessionCapabilities?.list),'会话列表 → Agent 历史。'],['会话分支',available(c.sessionCapabilities?.fork),'会话设置 → 分支会话（Agent 扩展）。'],['附加工作目录',available(c.sessionCapabilities?.additionalDirectories),'会话设置 → 附加目录。'],['图片附件',c.promptCapabilities?.image,'输入框 → 附件。'],['音频附件',c.promptCapabilities?.audio,'输入框 → 附件。'],['文本文件附件',c.promptCapabilities?.embeddedContext,'输入框 → 附件；直接发送文本资源。'],['资源链接',true,'输入框 → 资源链接。链接不代表客户端已读取目标内容。'],['权限请求',true,'Agent 发起时显示其原始操作说明、参数和允许 / 拒绝选项。'],['计划、用量与指令',true,'按 Agent 实际推送显示计划、上下文用量和 / 指令。'],['客户端文件 / 终端服务',false,'当前未宣告 ACP 客户端 fs / terminal。Agent 自带的读写和 shell 工具仍可运行，权限由 Agent 决定。'],['客户端交互式登录 / elicitation',false,'当前未宣告终端登录和结构化提问扩展；支持下方 Agent 自主管理的 authenticate 登录。']];
    for(const [name,enabled,description] of rows){const row=el('div',undefined,'capability');row.append(el('strong',`${enabled?'●':'○'} ${name} · ${enabled?'可用':'未提供 / 未实现'}`),el('small',description));this.root.append(row);}
    if(available(c.providers)){this.root.append(el('h3','模型供应商'));action(this.root,'查看 / 配置 Agent 供应商',()=>this.providers(),this.report);this.root.append(hint('仅在 Agent 声明 providers 扩展时提供。与启动环境变量配置分别生效。'));}
    if(agent?._meta?.steering?.supported){this.root.append(el('div','● 运行中追加指令 · 输入框旁的「追加指令」按钮','capability'));}
    if(s?.subagents?.length){this.root.append(el('h3','子 Agent'));for(const child of s.subagents){const row=el('div',undefined,'capability');row.append(el('strong',child.name || child.subagentSessionId),hint([child.task,child.state ?? child.status].filter(Boolean).join(' · ')));this.root.append(row);}}
    if(s){
      this.root.append(el('h3','登录'));
      if(s.authStatus)this.root.append(el('pre',readable(s.authStatus),'output'));
      for(const method of agent?.authMethods ?? []){this.root.append(hint(method.description || method.name));const b=action(this.root,method.name,async()=>{await this.call('acp.agent.authenticate',{sessionId:s.id,methodId:method.id});this.report('认证已完成，请连接会话。');},this.report);b.disabled=Boolean(method.type && method.type!=='agent');}
      if(available(c.auth?.logout))action(this.root,'退出 Agent 登录',()=>this.call('acp.agent.logout',{sessionId:s.id}),this.report,'quiet');
    }
    const raw=el('details',undefined,'detail-section');raw.append(el('summary','查看原始能力声明'),el('pre',readable({agent:agent ?? {},client:this.state.clientCapabilities ?? {}}),'output'));this.root.append(raw);
  }
  async providers(){
    const s=this.state.session;if(!s)return;await this.open('providers');const token=this.token,result=await this.call('acp.agent.providers.list',{sessionId:s.id});if(token!==this.token)return;
    this.root.append(hint('Agent 返回的供应商端点设置；保存可能重启它的内部模型服务。认证请求头只发送给当前 Agent，页面状态不包含密钥。'));
    for(const provider of result.providers ?? []){
      const section=el('section',undefined,'section');section.append(el('h3',provider.providerId));this.root.append(section);
      const api=field(section,'API 协议',select(provider.supported.map(value=>({value})),provider.current?.apiType || provider.supported[0]));
      const url=field(section,'API 地址',input(provider.current?.baseUrl || ''));
      const headers=field(section,'HTTP 请求头（每行 NAME=value）',area(''),'不回显已保存的敏感值。留空时不发送 headers 字段。');headers.autocomplete='off';
      action(section,'保存供应商',async()=>{const map={};for(const line of headers.value.split(/\r?\n/).filter(Boolean)){const at=line.indexOf('=');if(at<1)throw new Error('请求头使用 NAME=value');map[line.slice(0,at).trim()]=line.slice(at+1);}await this.call('acp.agent.providers.set',{sessionId:s.id,providerId:provider.providerId,apiType:api.value,baseUrl:url.value.trim(),...(headers.value.trim()?{headers:map}:{})});headers.value='';this.report('供应商已更新。');},this.report);
      if(!provider.required)action(section,'禁用此供应商',()=>this.call('acp.agent.providers.disable',{sessionId:s.id,providerId:provider.providerId}),this.report,'quiet');
    }
    if(!result.providers?.length)this.root.append(hint('Agent 没有返回可配置的供应商。'));
  }
  async remote(cursor){
    if(!this.state.current){this.root.append(hint('先建立本地会话并配置 Agent，再查询远端历史。'));return;}
    const token=this.token,result=await this.call('acp.remote.list',{sessionId:this.state.current,...(cursor?{cursor}:{})});if(token!==this.token)return;
    if(!cursor)this.root.replaceChildren(hint('这些历史由 Agent 保存。导入时使用它原来的工作目录，不会自动暴露 Overlay 工具。'));
    for(const session of result.sessions ?? []){
      const row=el('div',undefined,'remote-row');row.append(el('strong',session.title || session.sessionId),el('p',session.cwd || '未提供工作目录'));this.root.append(row);
      const b=action(row,'打开',async()=>{const opened=await this.call('acp.remote.open',{agentSessionId:session.sessionId,cwd:session.cwd,title:session.title,additionalDirectories:session.additionalDirectories ?? []});await this.call('acp.session.connect',{sessionId:opened.sessionId});this.dialog.close();},this.report);b.disabled=!session.cwd;
    }
    if(!(result.sessions ?? []).length)this.root.append(hint('没有更多会话。'));
    if(result.nextCursor)action(this.root,'加载更多',event=>this.remote(result.nextCursor),this.report,'quiet');
  }
  async showTool(sessionId,messageId){await this.open('details');this.detail={sessionId,messageId};await this.refreshTool();}
  toolChanged(sessionId,messageId){if(this.detail?.sessionId===sessionId && this.detail.messageId===messageId && this.detail.before===undefined && !this.detailTimer)this.detailTimer=setTimeout(()=>{this.detailTimer=null;this.refreshTool().catch(error=>this.report(error.message));},350);}
  async refreshTool(before){
    if(!this.detail)return;this.detail.before=before;const token=this.token,sequence=this.detailSequence=(this.detailSequence ?? 0)+1,data=await this.call('acp.message.details',{sessionId:this.detail.sessionId,messageId:this.detail.messageId,...(before!==undefined?{before}:{})});if(token!==this.token || sequence!==this.detailSequence)return;
    const expanded=new Set([...this.root.querySelectorAll('details[open]')].map(node=>node.querySelector('summary')?.textContent)),scrollTop=this.root.scrollTop;
    this.root.replaceChildren(el('h3',data.tool.title || '工具调用'),hint(`${data.tool.kind || 'tool'} · ${data.tool.status || 'pending'}`));
    if(data.tool.locations?.length)this.root.append(hint(data.tool.locations.map(item=>`${item.path}${item.line?':'+item.line:''}`).join('\n')));
    if(data.total){this.root.append(hint(`输出 ${data.start}–${data.end} / ${data.total} 字符${data.dropped?'；较早的 '+data.dropped+' 字符已超出 1 MiB 保留上限':''}`));if(data.start)action(this.root,'查看更早输出',()=>this.refreshTool(data.start),this.report,'quiet');if(data.end<data.total)action(this.root,'回到最新输出',()=>this.refreshTool(),this.report,'quiet');this.root.append(el('pre',data.output,'output'));}
    for(const content of data.tool.content ?? []){
      if(content.type==='content' && content.content?.type==='text')this.root.append(el('pre',content.content.text.slice(0,65536),'output'));
      if(content.type==='diff'){const diff=el('details',undefined,'detail-section');diff.append(el('summary','文件变更：'+content.path),el('pre','原内容\n'+(content.oldText ?? '').slice(0,32768)+'\n新内容\n'+(content.newText ?? '').slice(0,32768),'output'));this.root.append(diff);}
      if(content.type==='terminal' && !data.total)this.root.append(hint('终端 '+content.terminalId+'（Agent 未发送可显示的输出）'));
    }
    for(const [key,name] of [['rawInput','输入参数'],['rawOutput','工具结果'],['_meta','退出状态与 Agent 扩展']])if(data.tool[key]!==undefined){const detail=el('details',undefined,'detail-section');detail.append(el('summary',name));const show=()=>{if(detail.open && !detail.querySelector('pre')){const text=readable(data.tool[key]);detail.append(el('pre',text.slice(0,65536)+(text.length>65536?'\n… 预览已限制为 65536 字符':''),'output'));}};detail.ontoggle=show;this.root.append(detail);if(expanded.has(name)){detail.open=true;show();}}
    this.root.scrollTop=scrollTop;
  }
  async resource(onAttach){
    await this.open('resource');this.root.append(hint('发送资源 URI，由 Agent 按自身权限访问。此操作不读取剪贴板或网页选中内容。'));
    const uri=field(this.root,'资源 URI',input()),name=field(this.root,'显示名称',input());
    action(this.root,'添加',()=>{const parsed=new URL(uri.value);onAttach({kind:'link',name:name.value || uri.value,uri:parsed.href});this.dialog.close();},this.report);
  }
}
