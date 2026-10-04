import {createInterface} from 'node:readline';
import {appendFileSync} from 'node:fs';
const send=value=>process.stdout.write(JSON.stringify({jsonrpc:'2.0',...value})+'\n');
const sessions=new Set(),prompts=new Map(),permissions=new Map();
const reply=(id,result)=>send({id,result});
const features=process.env.FAKE_FEATURES==='1',legacy=process.env.FAKE_LEGACY==='1';
let optionState=[{id:'model',name:'模型',category:'model',type:'select',currentValue:'a',options:[{group:'test',name:'测试模型',options:[{value:'a',name:'Model A'},{value:'b',name:'Model B'}]}]},{id:'reasoning',name:'推理强度',category:'thought_level',type:'select',currentValue:'high',options:[{value:'low',name:'Low'},{value:'high',name:'High'}]},{id:'fast',name:'快速模式',type:'boolean',currentValue:false}];
const state=()=>legacy?{modes:{currentModeId:'safe',availableModes:[{id:'safe',name:'Safe'},{id:'full',name:'Full'}]},models:{currentModelId:'a',availableModels:[{modelId:'a',name:'A'},{modelId:'b',name:'B'}]}}:{configOptions:optionState};
const update=(sessionId,value)=>send({method:'session/update',params:{sessionId,update:value}});
createInterface({input:process.stdin}).on('line',line=>{
  const message=JSON.parse(line),p=message.params ?? {};
  if(process.env.FAKE_RECORD)appendFileSync(process.env.FAKE_RECORD,JSON.stringify(message)+'\n');
  if(!message.method){const pending=permissions.get(message.id);if(pending){permissions.delete(message.id);reply(pending.id,{stopReason:'end_turn'});}return;}
  if(message.method==='initialize')return reply(message.id,{protocolVersion:1,agentInfo:{name:'test-agent',version:'1'},authMethods:[{id:'login',name:'Test login'},{id:'terminal',name:'Terminal login',type:'terminal'}],agentCapabilities:{loadSession:true,...(features?{auth:{logout:{}},providers:{},promptCapabilities:{image:true,embeddedContext:true},sessionCapabilities:{list:{},close:{},delete:{},fork:{},...(process.env.FAKE_NO_ROOTS?{}:{additionalDirectories:{}})}}:{})},...(features?{_meta:{steering:{supported:true}}}:{})});
  if(message.method==='session/new'){sessions.add('remote');if(features)update('remote',{sessionUpdate:'available_commands_update',availableCommands:[{name:'help',description:'Help'}]});return reply(message.id,{sessionId:'remote',...(features?state():{})});}
  if(message.method==='session/load' || message.method==='session/resume'){sessions.add(p.sessionId);if(features)update(p.sessionId,{sessionUpdate:'agent_message_chunk',content:{type:'text',text:'remote history'}});return reply(message.id,features?state():{});}
  if(message.method==='session/set_config_option'){
    const option=optionState.find(item=>item.id===p.configId);if(!option)return send({id:message.id,error:{code:-32602,message:'unknown option'}});
    option.currentValue=p.value;if(p.configId==='model')optionState.find(item=>item.id==='reasoning').currentValue='low';
    update(p.sessionId,{sessionUpdate:'config_option_update',configOptions:optionState});return reply(message.id,{configOptions:optionState});
  }
  if(message.method==='session/set_mode'){update(p.sessionId,{sessionUpdate:'current_mode_update',currentModeId:p.modeId});return reply(message.id,{});}
  if(message.method==='session/set_model')return reply(message.id,{});
  if(message.method==='session/list')return reply(message.id,{sessions:[{sessionId:'imported',title:'Remote session',cwd:process.cwd()}],...(p.cursor?{}:{nextCursor:'next'})});
  if(message.method==='session/fork')return reply(message.id,{sessionId:'fork',...state()});
  if(['session/close','session/delete','authenticate','logout','_session/steering','providers/set','providers/disable'].includes(message.method))return reply(message.id,{});
  if(message.method==='providers/list')return reply(message.id,{providers:[{providerId:'test',supported:['openai'],required:false,current:{apiType:'openai',baseUrl:'http://127.0.0.1'}}]});
  if(message.method==='session/cancel'){
    if(message.id!==undefined)process.exit(42);
    const pending=prompts.get(p.sessionId);if(pending){reply(pending,{stopReason:'cancelled'});prompts.delete(p.sessionId);}return;
  }
  if(message.method==='session/prompt'){
    if(!sessions.has(p.sessionId))return send({id:message.id,error:{code:-32000,message:'unknown session'}});
    const text=p.prompt.find(item=>item.type==='text')?.text ?? 'attachment-only';
    if(text==='exit')return process.exit(7);
    if(text==='hang'){prompts.set(p.sessionId,message.id);return;}
    if(text==='permission') {permissions.set(message.id,{id:message.id});return send({id:message.id,method:'session/request_permission',params:{sessionId:p.sessionId,toolCall:{title:'test'},options:[{optionId:'yes',name:'Allow',kind:'allow_once'}]}});}
    if(text==='features'){
      update(p.sessionId,{sessionUpdate:'plan',entries:[{content:'Inspect files',priority:'high',status:'in_progress'}]});
      update(p.sessionId,{sessionUpdate:'usage_update',used:100,size:20000,cost:{amount:.01,currency:'USD'}});
      update(p.sessionId,{sessionUpdate:'session_info_update',title:'Agent title'});
      update(p.sessionId,{sessionUpdate:'tool_call',toolCallId:'t1',title:'Run command',kind:'execute',status:'in_progress',rawInput:{command:'echo safe'},_meta:{terminal_info:{terminal_id:'t1'}}});
      update(p.sessionId,{sessionUpdate:'tool_call_update',toolCallId:'t1',_meta:{terminal_output_delta:{data:'first\n',terminal_id:'t1'}}});
      update(p.sessionId,{sessionUpdate:'tool_call_update',toolCallId:'t1',_meta:{terminal_output_delta:{data:'second\n',terminal_id:'t1'}}});
      update(p.sessionId,{sessionUpdate:'tool_call_update',toolCallId:'t1',status:'completed',_meta:{terminal_exit:{exit_code:0}}});
    }
    const notification={method:'session/update',params:{sessionId:p.sessionId,update:{sessionUpdate:'agent_message_chunk',content:{type:'text',text:'你好 '+text}}}};
    const bytes=Buffer.from(JSON.stringify({jsonrpc:'2.0',...notification})+'\n');const at=bytes.indexOf(Buffer.from('你'))+1;
    process.stdout.write(bytes.subarray(0,at));setTimeout(()=>{process.stdout.write(bytes.subarray(at));reply(message.id,{stopReason:'end_turn'});},20);
    return;
  }
  if(message.id!==undefined)send({id:message.id,error:{code:-32601,message:'Unknown method'}});
});
