// ACP v1 state, kept separate from transport and presentation. Unknown options
// remain visible; only negotiated, understood option types can be submitted.
export const clientCapabilities={session:{configOptions:{boolean:{}}},_meta:{terminal_output_delta:true}};
export const offered=value=>value!==null && value!==undefined && value!==false;
export function optionValues(option){return (option.options ?? []).flatMap(item=>Array.isArray(item.options)?item.options:[item]);}
export function validateOption(options,id,value){
  const option=options.find(item=>item.id===id);
  if(!option)throw new Error('Agent 未提供此配置项');
  if(option.type==='boolean'){if(typeof value!=='boolean')throw new Error('配置值必须是布尔值');}
  else if(option.type==='select'){if(!optionValues(option).some(item=>item.value===value))throw new Error('配置值不在 Agent 提供的选项内');}
  else throw new Error(`暂不支持配置类型：${option.type}`);
  return option;
}
export function applySessionState(session,result={}){
  for(const key of ['configOptions','modes','models'])if(result[key]!==undefined)session[key]=result[key];
}
export function applySessionUpdate(session,update){
  switch(update.sessionUpdate){
    case 'config_option_update':session.configOptions=update.configOptions ?? [];return true;
    case 'current_mode_update':session.modes={...session.modes,currentModeId:update.currentModeId};return true;
    case 'available_commands_update':session.availableCommands=update.availableCommands ?? [];return true;
    case 'plan':session.plan=update.entries ?? [];return true;
    case 'usage_update':session.usage={...update};delete session.usage.sessionUpdate;return true;
    case 'session_info_update':if(typeof update.title==='string' && !session.customTitle)session.title=update.title;session.info={...session.info,...update};return true;
    case 'subagent_spawned':case 'subagent_state_update':{
      const children=session.subagents ??= [];
      let child=children.find(item=>item.subagentSessionId===update.subagentSessionId);
      if(!child){child={subagentSessionId:update.subagentSessionId};children.push(child);}
      Object.assign(child,update);return true;
    }
    default:return false;
  }
}
// Stream output is independent of tool status. Never overwrite the accumulated
// output with the final terminal_exit event, or ship it in every state update.
const maxOutput=1024*1024;
export function mergeTool(message,update){
  const meta=update._meta ?? {},old=message.tool ?? {};
  const {terminal_output_delta,terminal_output,mcp_output_delta,...rest}=meta;
  message.tool={...old,...update,_meta:{...old._meta,...rest}};
  for(const [value,append] of [[terminal_output,false],[terminal_output_delta,true],[mcp_output_delta,true]]){
    if(value===undefined)continue;
    const text=typeof value==='string'?value:(value?.data ?? value?.output ?? value?.text ?? '');
    if(typeof text!=='string')continue;
    message.output=append?(message.output ?? '')+text:text;
    if(message.output.length>maxOutput){message.outputDropped=(message.outputDropped ?? 0)+message.output.length-maxOutput;message.output=message.output.slice(-maxOutput);}
  }
  message.revision=(message.revision ?? 0)+1;
  message.content=`${message.tool.title || '工具调用'} · ${message.tool.status || 'pending'}`;
}
export function briefMessage(message){
  const {tool,output,outputDropped,...brief}=message;
  if(tool)brief.toolSummary={kind:tool.kind,status:tool.status,revision:message.revision ?? 0};
  return brief;
}
