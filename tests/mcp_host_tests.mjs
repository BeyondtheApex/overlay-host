import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {fileURLToPath} from 'node:url';
import {createInterface} from 'node:readline';
import {HostClient} from '../plugins/mcp_gateway/host-client.mjs';
import {objectSchema,toolDescription,toolResult,selectTools} from '../plugins/mcp_gateway/tools.mjs';
const host=spawn(process.argv[2],[],{stdio:['pipe','pipe','inherit']});
const port=await new Promise((resolve,reject)=>{host.once('error',reject);createInterface({input:host.stdout}).once('line',line=>resolve(Number(line)));});
const client=new HostClient(port);
let child;
try {
  await client.connect();
  const referenced={anyOf:[{$ref:'#/definitions/Args'},{type:'string'}],definitions:{Args:{type:'object',required:['x'],properties:{x:{type:'number'}},additionalProperties:false}}};
  for(const schema of [referenced,{...referenced,$id:'https://example.invalid/args.json'},
    {anyOf:[{$ref:'#/definitions/Args'}],definitions:{Args:{$id:'nested.json',type:'object',required:['x'],properties:{x:{$ref:'#/definitions/Number'}},definitions:{Number:{type:'number'}}}}}]) {
    const converted=objectSchema(schema);
    assert.equal((await client.request('test.schema.validate',{schema:converted,value:{value:{x:1}}})).code,0);
    assert.notEqual((await client.request('test.schema.validate',{schema:converted,value:{value:{x:'wrong'}}})).code,0);
    const command={name:'test.union',inputSchema:schema,outputSchema:schema};
    const result=toolResult({x:1},undefined,command);
    assert.deepEqual(result.structuredContent,{value:{x:1}});
    assert.equal((await client.request('test.schema.validate',{schema:toolDescription(command).outputSchema,value:result.structuredContent})).code,0);
  }
  assert.equal(selectTools([{name:'fyde-tools.status',owner:'fyde-tools',inputSchema:{type:'object'}}],['fyde-tools.status']).length,1);
  const literal={$ref:'#/keep-literal',nested:{$id:'data',value:1}};
  const literalSchema={const:literal,default:literal,examples:[literal]};
  const wrappedLiteral=objectSchema(literalSchema);
  assert.deepEqual(wrappedLiteral.properties.value,literalSchema);
  assert.equal((await client.request('test.schema.validate',{schema:wrappedLiteral,value:{value:literal}})).code,0);
  const raw=await client.request('overlay.commands.describe',{name:'test.move'});assert.equal(typeof raw.requestId,'string');
  assert.equal(JSON.parse(raw.result).inputSchema.properties.x.type,'number');
  for(let i=0;i<2;i++) {
    child=spawn(process.execPath,[fileURLToPath(new URL('../plugins/mcp_gateway/server.mjs',import.meta.url)),'--port',String(port),'--tools','test.move,overlay.ime.provider.set']);
    const waiters=new Map();createInterface({input:child.stdout}).on('line',line=>{const message=JSON.parse(line);waiters.get(message.id)?.(message);});
    let id=0;
    const request=(method,params={})=>new Promise((resolve,reject)=>{const next=++id;const timer=setTimeout(()=>reject(new Error('MCP response timeout')),3000);waiters.set(next,value=>{clearTimeout(timer);resolve(value);});child.stdin.write(JSON.stringify({jsonrpc:'2.0',id:next,method,params})+'\n');});
    await request('initialize');
    const list=await request('tools/list');assert.equal(list.result.tools[0].inputSchema.properties.x.type,'number');
    assert.equal(list.result.tools.some(tool=>tool.name.startsWith('overlay.ime.')),false);
    const result=await request('tools/call',{name:'test.move',arguments:{x:42+i}});assert.deepEqual(result.result.structuredContent,{x:42+i});
    const bad=await request('tools/call',{name:'test.move',arguments:{x:'wrong'}});assert.equal(bad.result.isError,true);
    child.stdin.end();await new Promise(resolve=>child.once('exit',resolve));
  }
  console.log('Real host TCP -> MCP schema discovery, validation, execution and independent client IDs passed.');
}finally{client.close();child?.kill();host.stdin.end('\n');await new Promise(resolve=>host.once('exit',resolve));}
