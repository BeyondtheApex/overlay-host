import {createInterface} from 'node:readline';
import {HostClient} from './host-client.mjs';
import {selectTools,toolDescription,toolResult,bindTool} from './tools.mjs';
const args=process.argv.slice(2);
const option=name=>{const i=args.indexOf(name);return i<0?undefined:args[i+1];};
const selected=String(option('--tools') ?? process.env.OVERLAY_MCP_TOOLS ?? '').split(',').map(s=>s.trim()).filter(Boolean);
const bindings=JSON.parse(option('--bindings') ?? '{}');
const client=new HostClient(Number(option('--port') || process.env.OVERLAY_PORT || 43127));
const send=value=>process.stdout.write(JSON.stringify(value)+'\n');
const fail=(id,code,message)=>send({jsonrpc:'2.0',id,error:{code,message}});
let initialized=false, connected;
async function call(name,args,scope) {
  if(client.socket?.destroyed)connected=null;
  connected ??= client.connect().catch(error=>{connected=null;throw error;});
  await connected;
  const reply=await client.request(name,args,scope);
  if(reply.code!==0) throw new Error(reply.error || `Overlay command failed: ${name}`);
  return JSON.parse(reply.result || 'null');
}
async function handle(message) {
  const {id,method}=message;
  if(id===undefined) return;
  const params=message.params ?? {};
  if(typeof params!=='object' || Array.isArray(params))return fail(id,-32602,'params must be an object');
  // Notifications, including cancellation, never receive a response.
  if(method==='initialize') {
    initialized=true;
    const versions=['2025-06-18','2025-03-26','2024-11-05'];
    return send({jsonrpc:'2.0',id,result:{protocolVersion:versions.includes(params.protocolVersion)?params.protocolVersion:versions[0],capabilities:{tools:{listChanged:false}},serverInfo:{name:'overlay-mcp',version:'0.2.0'}}});
  }
  if(method==='ping') return send({jsonrpc:'2.0',id,result:{}});
  if(!initialized) return fail(id,-32000,'initialize is required');
  if(!['tools/list','tools/call'].includes(method)) return fail(id,-32601,'method not found');
  const commands=selected.length ? selectTools(await call('overlay.commands.list'),selected) : [];
  if(method==='tools/list') return send({jsonrpc:'2.0',id,result:{tools:commands.map(c=>toolDescription(bindTool(c,bindings[c.name]).command))}});
  const tool=commands.find(item=>item.name===params.name);
  if(!tool) return fail(id,-32602,'tool is not selected or has no object input schema');
  try { send({jsonrpc:'2.0',id,result:toolResult(await call(tool.name,bindTool(tool,bindings[tool.name]).merge(params.arguments ?? {}),commands.map(item=>item.name)),undefined,tool)}); }
  catch(error) { send({jsonrpc:'2.0',id,result:toolResult(null,error.message)}); }
}
const input=createInterface({input:process.stdin,crlfDelay:Infinity});
input.on('line',line=>{
  let message;
  try { message=JSON.parse(line); } catch { return fail(null,-32700,'invalid JSON'); }
  if(!message || typeof message!=='object' || Array.isArray(message) || message.jsonrpc!=='2.0' || typeof message.method!=='string') return fail(message?.id ?? null,-32600,'invalid request');
  void handle(message).catch(error=>fail(message.id,-32603,error.message));
});
input.on('close',()=>client.close());
