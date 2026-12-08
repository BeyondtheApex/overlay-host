import assert from 'node:assert/strict';
import {mkdtemp,rm,readFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';
import {activate as activateAcp} from '../plugins/acp/plugin.mjs';
import {activate as activateTemplates} from '../plugins/command_templates/plugin.mjs';
import {activate as activateMarkdown} from '../plugins/markdown_container/plugin.mjs';
import {materializeAttachments} from '../plugins/acp/workflow.mjs';
import {bindTool,toolDescription} from '../plugins/mcp_gateway/tools.mjs';
import {validateForm} from '../plugins/command_templates/contracts.mjs';
import {defaultDelivery} from '../plugins/clipboard_actions/defaults.mjs';
const root=await mkdtemp(join(tmpdir(),'overlay-delivery-'));
const commands=new Map(),contracts=new Map(),delivered=[];let activeScope=null,askQuestion=false,followup=false,failDelivery=false;
let nextPage=40,lastBinding,continuationInteraction=null;
const delay=ms=>new Promise(r=>setTimeout(r,ms));
async function until(fn){for(let i=0;i<500;i++){const r=await fn();if(r)return r;await delay(10);}throw Error('timeout');}
const resolve=(v,inputs,results={})=>{
  if(Array.isArray(v))return v.map(x=>resolve(x,inputs,results));
  if(v&&typeof v==='object'){
    if(Object.keys(v).length===1&&Object.hasOwn(v,'$literal'))return v.$literal;
    if(Object.keys(v).length===1&&(Object.hasOwn(v,'$input')||Object.hasOwn(v,'$result'))){let out=Object.hasOwn(v,'$input')?inputs:results;for(const k of (v.$input??v.$result).split('.').filter(Boolean))out=out[k];return out;}
    return Object.fromEntries(Object.entries(v).map(([k,x])=>[k,resolve(x,inputs,results)]));
  }return v;
};
const call=async(n,a={})=>{
  if(n==='overlay.profile.list')return {databasePath:join(root,'profile.db')};
  if(n==='overlay.plugin.settings.register')return {};
  if(n==='overlay.commands.describe')return {name:a.name};
  if(n==='overlay.view.state.bind')return {visible:true,transform:[720,0,0,0,0,480,0,0,0,0,1,0,0,0,100,1]};
  if(n==='overlay.scene.outputs.list')return [{id:7,kind:'desktop.overlay',width:1920,height:1080}];
  if(n==='overlay.page.create'){const page=nextPage++;return {page,view:page+100,node:page+200,surface:page+300};}
  if(n==='overlay.scene.node.create')return {id:999};
  if(n==='overlay.page.status')return {browserCreated:true,loading:false};
  if(n==='mcp.gateway.server.config'){
    lastBinding=a.bindings['acp.interaction.request'].binding;
    if(followup){
      followup=false;
      const request={binding:a.bindings['acp.interaction.request'].binding,mode:'followup',question:'继续探索',choices:[{label:'有什么边界情况？',response:'请结合原题解释容易忽略的边界情况。'},{label:'能换一种解法吗？',response:'请给出另一种解法并比较复杂度。'}]};
      assert.throws(()=>commands.get('acp.interaction.request')({...request,choices:request.choices.slice(0,1)}),/exactly two/);
      assert.throws(()=>commands.get('acp.interaction.request')({...request,allowCustom:false}),/custom reply/);
      const accepted=commands.get('acp.interaction.request')(request);assert.match(accepted.instruction,/complete final answer/);
    }
    if(askQuestion){askQuestion=false;commands.get('acp.interaction.request')({binding:a.bindings['acp.interaction.request'].binding,question:'希望怎么处理？',choices:[{label:'概括',response:'请概括'},{label:'分析',response:'请分析'},{label:'翻译',response:'请翻译'}]});}
    return {name:'overlay',command:'node',args:[],env:[]};
  }
  if(n==='overlay.command.sequence.run'){
    const results={};for(const step of a.steps){if(a.allowedCommands&&!a.allowedCommands.includes(step.command))throw Error('scope denied');const value=await call(step.command,resolve(step.args??{},a.inputs,results));if(step.saveAs)results[step.saveAs]=value;}return {results};
  }
  if(n==='test.target'){
    if(failDelivery)throw Error('target unavailable');
    if(a.status==='running'&&a.context.tabId==='branch-transitions'&&continuationInteraction){
      commands.get('acp.interaction.request')({binding:lastBinding,...continuationInteraction});continuationInteraction=null;
    }
    delivered.push(a);return {};
  }
  if(commands.has(n))return commands.get(n)(a);
  if(n.startsWith('overlay.'))return {};
  throw Error('unexpected '+n);
};
const overlay={host:{call,context:()=>({allowedCommands:activeScope})},commands:{register(n,d,fn,metadata){commands.set(n,fn);contracts.set(n,metadata);}}};
let stopTemplates,stopAcp,stopMarkdown;
try{
  stopTemplates=await activateTemplates(overlay);stopAcp=await activateAcp(overlay);stopMarkdown=await activateMarkdown(overlay);
  await call('acp.config.set',{command:process.execPath,args:[fileURLToPath(new URL('./fake_acp_agent.mjs',import.meta.url))],cwd:root,requestTimeoutMs:1000,turnTimeoutMs:2000});
  const delivery={steps:[{command:'test.target',args:{$input:''}}],statusSteps:[{command:'test.target',args:{$input:''}}],replySteps:[{command:'acp.prompt',args:{sessionId:{$input:'sessionId'},expectedTurnId:{$input:'turnId'},text:{$input:'form.response'}}}],context:{tabId:'bound-target'}};
  askQuestion=true;
  const start=await call('acp.prompt',{newSession:true,makeCurrent:false,text:'initial',delivery});
  await until(()=>delivered.find(x=>x.status==='waiting'));
  const answer=delivered.find(x=>x.status==='waiting');assert.equal(answer.context.tabId,'bound-target');assert.equal(answer.interaction.choices.length,4);assert.equal(answer.text,'你好 initial');
  assert.equal((await call('acp.session.list',{kind:'ask'})).visible,false);assert.equal((await call('acp.session.current.get')).sessionId,null);
  assert(!JSON.stringify(await call('acp.session.list',{kind:'ask'})).includes('binding'));
  const href=answer.interaction.choices[3].href;assert.match(href,/^overlay-action:\/\/.*\/3$/);
  // Restart restores the session, destination and action; no duplicate scheduler.
  await stopAcp();await stopTemplates();stopTemplates=await activateTemplates(overlay);stopAcp=await activateAcp(overlay);
  const action=await call('command-templates.action.resolve',{id:answer.interaction.id});assert.equal(action.status,'open');assert(!('steps' in action));assert(!('context' in action));
  await assert.rejects(call('command-templates.action.submit',{id:action.id,choiceId:'3',values:{unexpected:'x'}}),/Unknown form/);
  const submitted=await Promise.all([call('command-templates.action.submit',{id:action.id,choiceId:'3',values:{response:'自定义回答'}}),call('command-templates.action.submit',{id:action.id,choiceId:'3',values:{response:'重复'}})]);
  assert(submitted.every(x=>x.status==='submitting'||x.status==='submitted'));
  await until(()=>delivered.find(x=>x.status==='completed'&&x.text==='你好 自定义回答'));
  const history=await call('acp.session.history',{sessionId:start.sessionId});assert.equal(history.messages.filter(m=>m.role==='user').length,2);assert(!history.messages.some(m=>m.content==='重复'));
  const last=delivered.at(-1);assert.equal(last.sessionId,start.sessionId);assert.equal(last.context.tabId,'bound-target');
  await assert.rejects(call('acp.prompt',{sessionId:start.sessionId,expectedTurnId:start.turnId,text:'old'}),/旧回复/);
  // Template execution errors are distinct from a successful Agent turn and can
  // be retried without another model request.
  failDelivery=true;await call('acp.prompt',{sessionId:start.sessionId,text:'delivery-fail'});
  await until(async()=>{const s=await call('acp.session.list',{kind:'ask'});return s.sessions.find(x=>x.id===start.sessionId).status==='idle';});
  assert.equal((await call('acp.turn.status',{sessionId:start.sessionId})).turn.deliveryStatus,'error');
  failDelivery=false;await call('acp.delivery.retry',{sessionId:start.sessionId});
  await until(()=>delivered.find(x=>x.text==='你好 delivery-fail'));
  await until(async()=>(await call('acp.session.list',{kind:'ask'})).sessions.find(x=>x.id===start.sessionId).status==='idle');
  const hanging=await call('acp.prompt',{sessionId:start.sessionId,text:'hang'});
  const running=await until(()=>delivered.findLast(x=>x.turnId===hanging.turnId&&x.status==='running'&&x.controls?.length));
  const cancel=running.controls[0];await call('command-templates.action.submit',{id:cancel.id,choiceId:'0'});
  const cancelled=await until(()=>delivered.findLast(x=>x.status==='cancelled'));
  assert.equal(cancelled.controls[0].choices[0].label,'重试本次请求');
  await until(async()=>(await call('acp.session.list',{kind:'ask'})).sessions.find(x=>x.id===start.sessionId).status==='idle');
  await call('acp.prompt',{sessionId:start.sessionId,text:'permission'});
  const permission=await until(()=>delivered.findLast(x=>x.status==='permission'));
  await call('command-templates.action.submit',{id:permission.interaction.id,choiceId:'0'});
  await until(async()=>(await call('acp.session.list',{kind:'ask'})).sessions.find(x=>x.id===start.sessionId).status==='idle');
  assert.equal((await call('acp.turn.status',{sessionId:start.sessionId})).turn.status,'completed');
  // Optional suggestions append to a complete answer; they neither wait nor pin
  // Ask retention. All four links reuse the same guarded continuation group.
  const followupDelivery={...delivery,followupChoices:defaultDelivery.followupChoices};
  followup=true;
  const suggested=await call('acp.prompt',{newSession:true,makeCurrent:false,text:'clear task',delivery:followupDelivery});
  const final=await until(()=>delivered.find(x=>x.turnId===suggested.turnId&&x.status==='completed'));
  assert.equal(final.interaction,null);assert.equal(final.text,'你好 clear task');assert.equal(final.controls.length,1);
  const links=final.controls[0];assert.deepEqual(links.choices.map(c=>c.label),['详细解释','有什么边界情况？','能换一种解法吗？','自定义']);
  assert.equal(links.choices[3].fields.length,1);assert(!links.choices.some(c=>c.label==='继续提问'));
  assert(!('interactionId' in (await call('acp.turn.status',{sessionId:suggested.sessionId})).turn));
  assert.equal(JSON.parse(await readFile(join(root,'plugins/data/command-templates/state.json'),'utf8')).actions[links.id].transient,true);
  await until(async()=>(await call('acp.session.list',{kind:'ask'})).sessions.find(s=>s.id===suggested.sessionId).status==='idle');
  await stopAcp();await stopTemplates();stopTemplates=await activateTemplates(overlay);stopAcp=await activateAcp(overlay);
  await call('command-templates.action.submit',{id:links.id,choiceId:'1'});
  const continued=await until(()=>delivered.find(x=>x.sessionId===suggested.sessionId&&x.text==='你好 请结合原题解释容易忽略的边界情况。'));
  assert.equal(continued.context.tabId,'bound-target');
  const detailed=continued.controls[0];assert.deepEqual(detailed.choices.map(c=>c.label),['详细解释','自定义'],'missing model suggestions are not fabricated');
  await call('command-templates.action.submit',{id:detailed.id,choiceId:'0'});
  const explained=await until(()=>delivered.find(x=>x.sessionId===suggested.sessionId&&x.text==='你好 '+defaultDelivery.followupChoices[0].response));
  await until(async()=>(await call('acp.session.list',{kind:'ask'})).sessions.find(s=>s.id===suggested.sessionId).status==='idle');
  await call('acp.session.archive',{sessionId:suggested.sessionId,archived:true});
  assert.equal((await call('command-templates.action.resolve',{id:explained.controls[0].id})).status,'revoked','optional follow-ups do not block archiving');
  // Exercise both branches through the actual caller preset, action service and
  // Markdown container, including reuse of a live Agent connection.
  const markdownDelivery={...defaultDelivery,context:{tabId:'branch-transitions',title:'Branch transitions'}};
  for(const phase of ['steps','statusSteps'])markdownDelivery[phase]=[...defaultDelivery[phase],{command:'test.target',args:{$input:''}}];
  askQuestion=true;
  const branching=await call('acp.prompt',{newSession:true,makeCurrent:false,text:'unclear task',delivery:markdownDelivery});
  const tab=()=>commands.get('markdown-container.status')().tabs.find(t=>t.id==='branch-transitions');
  const branchIdle=()=>until(async()=>(await call('acp.session.list',{kind:'ask'})).sessions.find(s=>s.id===branching.sessionId).status==='idle');
  const branchResult=status=>until(()=>delivered.findLast(x=>x.sessionId===branching.sessionId&&x.status===status));
  const firstClarification=await branchResult('waiting');await branchIdle();
  // Detailed current-session metadata exposes in-flight delivery operations;
  // the bounded collection list deliberately omits that transient busy flag.
  await call('acp.session.current.set',{sessionId:branching.sessionId});
  assert.equal(tab().interaction.id,firstClarification.interaction.id);assert.deepEqual(tab().controls,[]);
  assert(!tab().interaction.choices.some(c=>c.label==='详细解释'),'clarification does not append optional explanation');
  await call('markdown-container.autoscroll',false);
  const expectedBlocks=[{id:branching.turnId,markdown:'你好 unclear task'}];
  const assertBlocks=()=>{
    assert.deepEqual(tab().blocks,expectedBlocks,'branch changes preserve prior answers and unique turn blocks');
    assert.equal(tab().markdown,expectedBlocks.map(b=>b.markdown).filter(Boolean).join('\n\n---\n\n'));
    assert.equal(tab().autoScroll,false,'branch changes and redelivery preserve manual pause');
  };
  const redeliver=async()=>{
    const before=delivered.length;
    await call('acp.delivery.retry',{sessionId:branching.sessionId});
    await until(()=>delivered.length>before);
    await until(async()=>!(await call('acp.page.ready')).session.busy);
    assertBlocks();
    assert.equal((await call('acp.session.history',{sessionId:branching.sessionId})).messages.filter(m=>m.role==='user').length,expectedBlocks.length,'redelivery never sends another model prompt');
  };
  assertBlocks();await redeliver();
  assert.equal(tab().interaction.id,firstClarification.interaction.id);
  const predicted={mode:'followup',question:'继续探索',choices:[{label:'检查边界',response:'请检查边界'},{label:'比较解法',response:'请比较解法'}]};
  const clarification={mode:'clarify',question:'具体检查什么？',choices:[{label:'输入范围',response:'检查输入范围'},{label:'异常处理',response:'检查异常处理'}]};
  for(const [request,choiceId,values,reply] of [[predicted,'1',undefined,'请分析'],[clarification,'1',undefined,'请检查边界'],[predicted,'2',{response:'检查空输入'},'检查空输入']]){
    const previous=tab().interaction??tab().controls[0];
    const previousTurn=expectedBlocks.at(-1).id;
    const before=delivered.length;
    continuationInteraction=request;
    await call('command-templates.action.submit',{id:previous.id,choiceId,...(values?{values}:{})});
    const status=request.mode==='clarify'?'waiting':'completed';
    const next=await until(()=>delivered.slice(before).find(x=>x.sessionId===branching.sessionId&&x.status===status));
    await branchIdle();assert.equal(continuationInteraction,null);assert.equal(next.text,'你好 '+reply);
    const running=delivered.slice(before).find(x=>x.sessionId===branching.sessionId&&x.status==='running');
    assert.equal(running.interaction,null);assert.equal(running.controls[0].choices[0].label,'取消','starting a new turn replaces the old footer');
    assert.notEqual(next.turnId,previousTurn);
    expectedBlocks.push({id:next.turnId,markdown:next.text});assertBlocks();
    if(request.mode==='clarify'){
      assert.equal(tab().interaction.id,next.interaction.id);assert.deepEqual(tab().controls,[]);
      assert.equal((await call('acp.turn.status',{sessionId:branching.sessionId})).turn.interactionId,next.interaction.id);
    }else{
      assert.equal(tab().interaction,null);assert.equal(tab().controls.length,1);
      assert.deepEqual(tab().controls[0].choices.map(c=>c.label),['详细解释','检查边界','比较解法','自定义']);
      assert(!('interactionId' in (await call('acp.turn.status',{sessionId:branching.sessionId})).turn));
    }
    assert.equal((await call('command-templates.action.resolve',{id:previous.id})).status,'submitted','used choices retain their terminal state and cannot submit again');
    await assert.rejects(call('acp.prompt',{sessionId:branching.sessionId,expectedTurnId:previousTurn,text:'stale branch'}),/旧回复/);
    await redeliver();
  }
  const latestAction=tab().controls[0].id;
  await stopAcp();await stopTemplates();await stopMarkdown();
  stopTemplates=await activateTemplates(overlay);stopAcp=await activateAcp(overlay);stopMarkdown=await activateMarkdown(overlay);
  assertBlocks();await redeliver();
  assert.equal(tab().controls[0].id,latestAction);assert.equal(tab().interaction,null);
  // Saved scopes survive callbacks and cannot be broadened by a later local click.
  activeScope=['test.target'];const scoped=await call('command-templates.action.create',{question:'scope',choices:[{label:'go'}],steps:[{command:'acp.prompt',args:{sessionId:start.sessionId,text:'forbidden'}}],allowedCommands:['test.target','acp.prompt']});activeScope=null;
  await call('command-templates.action.submit',{id:scoped.id,choiceId:'0'});
  await until(async()=>(await call('command-templates.action.resolve',{id:scoped.id})).status==='failed');
  const before=history.messages.length;assert(!(await call('acp.session.history',{sessionId:start.sessionId})).messages.some(m=>m.content==='forbidden'));
  assert.throws(()=>validateForm({values:{fixed:17},fields:[{name:'n',type:'number',label:'n',minimum:1,required:true}]},{n:'1'}),/Invalid value/);
  assert.deepEqual(validateForm({values:{fixed:17},fields:[{name:'n',type:'number',label:'n',minimum:1,required:true}]},{n:2}),{fixed:17,n:2});
  const command={name:'acp.interaction.request',summary:'Clarify',inputSchema:contracts.get('acp.interaction.request').inputSchema};
  const bound=bindTool(command,{binding:'private'});assert(!('binding' in toolDescription(bound.command).inputSchema.properties));assert.deepEqual(bound.merge({question:'q'}),{question:'q',binding:'private'});assert.throws(()=>bound.merge({binding:'spoof'}),/override/);
  // Large binary input crosses only chunk-sized host calls and is consumed on
  // both success and failure. No filename or image placeholder substitution.
  const bytes=Buffer.alloc(1800000,73),reads=[],released=[];
  const buffers=async(n,a)=>{if(n==='overlay.buffer.query')return {size:bytes.length,mimeType:'image/png',generation:2};if(n==='overlay.buffer.read'){reads.push(a.length);return {buffer:{generation:2},base64:bytes.subarray(a.offset,a.offset+a.length).toString('base64')};}if(n==='overlay.buffer.release')released.push(a.id);};
  const media=await materializeAttachments([{kind:'image',name:'large',bufferId:5,consumeBuffer:true}],buffers);assert.deepEqual(Buffer.from(media[0].data,'base64'),bytes);assert(Math.max(...reads)<=262144);assert.deepEqual(released,[5]);
  await assert.rejects(materializeAttachments([{kind:'image',bufferId:6,data:'a',consumeBuffer:true}],buffers),/inline/);assert.deepEqual(released,[5,6]);
  let oldest;
  for(let i=0;i<260;i++){const action=await call('command-templates.action.create',{question:'',choices:[{label:'continue'}],steps:[{command:'test.target'}],transient:true});oldest??=action.id;}
  await assert.rejects(call('command-templates.action.resolve',{id:oldest}),/不存在/);
  assert(Object.keys(JSON.parse(await readFile(join(root,'plugins/data/command-templates/state.json'),'utf8')).actions).length<=256);
  console.log('PASS ACP delivery, cross-branch Markdown blocks, hidden page, caller templates, callback restart, custom form, double-click, stale guard, scope, redelivery, MCP binding and chunked media');
}finally{await stopAcp?.();await stopTemplates?.();await stopMarkdown?.();await rm(root,{recursive:true,force:true});}
