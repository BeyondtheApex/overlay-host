import assert from 'node:assert/strict';
import http from 'node:http';
import {readFile,mkdir} from 'node:fs/promises';
import {fileURLToPath} from 'node:url';
import {join,extname} from 'node:path';
import {chromium} from '../plugins/acp/node_modules/playwright/index.mjs';

const root=fileURLToPath(new URL('../plugins/acp/',import.meta.url));
const artifacts=fileURLToPath(new URL('../build/',import.meta.url));
const server=http.createServer(async(req,res)=>{
  try{const file=join(root,req.url==='/'?'index.html':req.url.slice(1));res.setHeader('Content-Type',({'.js':'text/javascript','.mjs':'text/javascript','.css':'text/css','.html':'text/html'})[extname(file)]||'text/plain');res.end(await readFile(file));}
  catch{res.writeHead(404);res.end();}
});
await new Promise(r=>server.listen(0,'127.0.0.1',r));
const browser=await chromium.launch({headless:true,channel:'msedge'});
try{
  const page=await browser.newPage({viewport:{width:900,height:650}}),errors=[];
  page.on('pageerror',e=>errors.push(e.message));
  await page.addInitScript(()=>{
    const make=(id,kind,archivedAt=null)=>({id,kind,title:id,cwd:'G:\\ai',createdAt:1,updatedAt:1,archivedAt,tools:[],additionalDirectories:[],status:'idle',connection:'disconnected',messageCount:0});
    const sessions=[make('Chat 1','chat'),make('Chat 2','chat'),...Array.from({length:127},(_,i)=>make('Ask '+String(i).padStart(3,'0'),'ask')),make('Archive 1','ask',1)];
    let current=sessions[0].id,revision=1;
    window.policy={enabled:true,archiveAfterDays:7,maxActive:100,deleteAfterDays:0,maxArchived:0,intervalMinutes:60};window.calls=[];
    const state=(filter={})=>{
      const {kind='chat',archived=false,limit=50,cursor}=filter,start=Number(cursor||0),all=sessions.filter(s=>s.kind===kind&&Boolean(s.archivedAt)===archived);
      return {page:1,view:1,current,session:sessions.find(s=>s.id===current)||null,sessions:all.slice(start,start+limit),permissions:[],clientCapabilities:{},collection:{kind,archived,limit,revision,nextCursor:start+limit<all.length?String(start+limit):null,counts:{chat:2,ask:sessions.filter(s=>s.kind==='ask'&&!s.archivedAt).length,archived:sessions.filter(s=>s.archivedAt).length}}};
    };
    window.overlayHostBridge={subscribe(fn){window.emit=fn;}};
    window.overlay={host:{async call(name,args={}){
      window.calls.push({name,args});
      if(name==='acp.page.ready'||name==='acp.session.list')return structuredClone(state(args));
      if(name==='acp.session.history')return {sessionId:args.sessionId,start:0,total:0,messages:[]};
      if(name==='acp.session.current.set'){current=args.sessionId;window.emit({method:'acp.state',payload:structuredClone(state())});return {sessionId:current};}
      if(name==='acp.session.archive'){
        sessions.find(s=>s.id===args.sessionId).archivedAt=args.archived?Date.now():null;
        if(args.archived&&current===args.sessionId)current=null;++revision;
        window.emit({method:'acp.state',payload:structuredClone(state())});return args;
      }
      if(name==='acp.ask.settings.get')return {...window.policy};
      if(name==='acp.ask.settings.set'){Object.assign(window.policy,args);return {...window.policy};}
      if(name==='acp.ask.cleanup')return {archived:0,deleted:0,skipped:0,hasMore:false};
      if(name==='acp.tools.catalog')return {tools:[]};
      return {};
    }}};
  });
  await page.goto(`http://127.0.0.1:${server.address().port}`);
  await page.locator('#sidebar-toggle').click();
  await page.waitForFunction(()=>document.querySelectorAll('#sessions .session').length===2);
  const filter=label=>page.locator('#session-collections button').filter({hasText:new RegExp('^'+label+' ')});
  const ready=async first=>page.waitForFunction(first=>document.querySelector('#sessions .session')?.textContent===first&&!document.querySelector('#session-list-status').textContent.includes('加载'),first);
  await filter('Ask').click();await ready('Ask 000');assert.equal(await page.locator('#sessions .session').count(),50);
  assert(await page.locator('#session-pages').evaluate(el=>el.getBoundingClientRect().bottom<=innerHeight),'pagination remains visible beside long lists');
  await mkdir(artifacts,{recursive:true});await page.screenshot({path:join(artifacts,'acp-ask-list.png')});
  await page.getByRole('button',{name:'下一页',exact:true}).click();await ready('Ask 050');assert.equal(await page.locator('#sessions .session').count(),50);
  await page.getByRole('button',{name:'下一页',exact:true}).click();await ready('Ask 100');assert.equal(await page.locator('#sessions .session').count(),27);
  assert(await page.getByRole('button',{name:'下一页',exact:true}).isDisabled());
  await page.getByRole('button',{name:'上一页',exact:true}).click();await ready('Ask 050');
  await page.getByRole('button',{name:'首页',exact:true}).click();await ready('Ask 000');
  await page.locator('#sessions .session-row').first().getByRole('button',{name:'归档',exact:true}).click();await ready('Ask 001');
  await filter('归档').click();await ready('Ask 000');assert.equal(await page.locator('#sessions .session').count(),2);
  await page.locator('#sessions .session').first().click();await page.waitForFunction(()=>document.querySelector('#session-title').textContent==='Ask 000');
  assert(await page.locator('#send').isDisabled(),'archived history is read-only until restored');
  await page.locator('#sessions .session-row').first().getByRole('button',{name:'恢复',exact:true}).click();await ready('Archive 1');
  await filter('Ask').click();await ready('Ask 000');
  for(let i=0;i<6;i++){await filter('会话').click();await ready('Chat 1');await filter('Ask').click();await ready('Ask 000');}
  assert.equal(await page.locator('#sessions .session-row').count(),50,'filtering never appends unbounded rows');
  const listCalls=await page.evaluate(()=>window.calls.filter(c=>c.name==='acp.session.list'));
  assert(listCalls.every(c=>c.args.limit===50));assert(listCalls.some(c=>c.args.cursor==='100'));
  await page.locator('#settings').click();await page.getByRole('button',{name:'Ask 管理',exact:true}).click();
  await page.getByLabel('闲置多少天后归档',{exact:true}).waitFor();
  assert.equal(await page.getByLabel('闲置多少天后归档',{exact:true}).inputValue(),'7');
  assert.equal(await page.getByLabel('归档多少天后永久删除',{exact:true}).inputValue(),'0');
  await page.screenshot({path:join(artifacts,'acp-ask-settings.png')});
  await page.getByLabel('最多保留多少个活跃 Ask',{exact:true}).fill('25');
  await page.getByLabel('闲置多少天后归档',{exact:true}).fill('0');
  await page.getByRole('button',{name:'保存 Ask 管理设置',exact:true}).click();
  await page.waitForFunction(()=>window.policy.maxActive===25&&window.policy.archiveAfterDays===0);
  await page.getByRole('button',{name:'按已保存规则立即整理',exact:true}).click();
  await page.waitForFunction(()=>window.calls.some(c=>c.name==='acp.ask.cleanup'));
  await page.locator('#drawer-close').click();await page.locator('#settings').click();
  await page.getByRole('button',{name:'Ask 管理',exact:true}).click();
  assert.equal(await page.getByLabel('最多保留多少个活跃 Ask',{exact:true}).inputValue(),'25');
  await page.setViewportSize({width:360,height:300});
  assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
  await page.locator('#drawer-close').click();
  assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
  assert.deepEqual(errors,[]);
  console.log('ACP session UI passed: separate tabs, bounded pages/navigation, archive/restore, saved policy, zero thresholds, narrow layout.');
}finally{await browser.close();await new Promise(r=>server.close(r));}
