import assert from 'node:assert/strict';
import http from 'node:http';
import {readFile} from 'node:fs/promises';
import {fileURLToPath} from 'node:url';
import {join,extname} from 'node:path';
import {chromium} from '../plugins/acp/node_modules/playwright/index.mjs';
const root=fileURLToPath(new URL('../plugins/acp/',import.meta.url));
const server=http.createServer(async(req,res)=>{try{const file=join(root,req.url==='/'?'index.html':req.url.slice(1));const body=await readFile(file);res.setHeader('Content-Type',({'.js':'text/javascript','.mjs':'text/javascript','.css':'text/css','.html':'text/html'})[extname(file)] || 'text/plain');res.end(body);}catch{res.writeHead(404);res.end();}});
await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
const browser=await chromium.launch({headless:true,channel:'msedge'});
try{
  const page=await browser.newPage({viewport:{width:900,height:700}});const errors=[];page.on('pageerror',error=>errors.push(error.message));
  await page.addInitScript(()=>{
    const messages=Array.from({length:200},(_,index)=>({id:'m'+index,role:'assistant',content:`## Message ${index}\n\n**bold** and text\n\n`}));
    window.testMessages=messages;
    window.overlayHostBridge={subscribe(fn){window.emit=fn;}};
    window.overlay={host:{async call(name,args){
      if(name==='acp.page.ready')return {current:'s',sessions:[{id:'s',title:'test',status:'idle'}],permissions:[]};
      if(name==='acp.session.history'){const end=args.before ?? messages.length,start=Math.max(0,end-args.limit);return {sessionId:'s',start,total:messages.length,messages:messages.slice(start,end)};}
      return {};
    }}};
  });
  await page.goto(`http://127.0.0.1:${server.address().port}`);
  await page.waitForSelector('strong');
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('Message 199'));
  assert.ok(await page.locator('.block').count()<60);
  await page.locator('#messages').evaluate(el=>el.scrollTop=0);
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('Message 150'));
  for(let i=0;i<3;i++){await page.locator('#older').click();await page.waitForTimeout(60);await page.locator('#messages').evaluate(el=>el.scrollTop=0);}
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('Message 0'));
  await page.locator('#messages').evaluate(el=>el.scrollTop=el.scrollHeight);
  await page.waitForTimeout(100);
  await page.evaluate(()=>{
    window.stableNode=[...document.querySelectorAll('.block')].find(node=>node.innerText.includes('Message 199'));
    window.emit({method:'acp.delta',payload:{sessionId:'s',messageId:'stream',role:'assistant',offset:0,replace:true,text:'**Streaming**'}});
  });
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('Streaming'));
  await page.evaluate(()=>window.emit({method:'acp.delta',payload:{sessionId:'s',messageId:'stream',role:'assistant',offset:13,text:' more'}}));
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('Streaming more'));
  assert.equal(await page.evaluate(()=>window.stableNode.isConnected),true);
  await page.evaluate(()=>{window.savedNode=[...document.querySelectorAll('.block')].find(node=>node.innerText.includes('Message 199'));window.emit({method:'acp.delta',payload:{sessionId:'s',messageId:'large',role:'assistant',offset:0,replace:true,text:'# Stream\n\n'+('code '.repeat(20000))}});});
  await page.waitForTimeout(200);
  assert.ok(await page.locator('.block').count()<60);
  assert.equal(await page.locator('script:not([src])').count(),0);
  await page.evaluate(()=>window.emit({method:'acp.delta',payload:{sessionId:'s',messageId:'unsafe',role:'assistant',offset:0,replace:true,text:'<img src=x onerror="window.pwned=true"><script>window.pwned=true</script>\n\n**safe**'}}));
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('safe'));
  assert.equal(await page.evaluate(()=>window.pwned),undefined);
  assert.equal(await page.locator('#messages img').count(),0);
  // Real state transition: intermediate assistant commentary belongs to the
  // same collapsible work group as thoughts/tools; keep only the final answer.
  await page.evaluate(()=>{
    window.testMessages.splice(0,window.testMessages.length,
      {id:'question',turnId:'turn-1',role:'user',content:'检查后给出结果'},
      {id:'progress',turnId:'turn-1',role:'assistant',content:'正在检查文件'},
      {id:'thinking',turnId:'turn-1',role:'thought',content:'reasoning '.repeat(20000)},
      {id:'command',turnId:'turn-1',role:'tool',content:'Get-ChildItem · completed',toolSummary:{status:'completed',revision:1}});
    window.groupState={current:'group',session:{id:'group',status:'running',turn:{id:'turn-1',status:'running',startedAt:1000}},sessions:[{id:'group',title:'Grouping',status:'running'}],permissions:[]};
    window.emit({method:'acp.state',payload:structuredClone(window.groupState)});
  });
  await page.waitForFunction(()=>document.querySelector('.tool-button')?.textContent.includes('Get-ChildItem'));
  assert.equal(await page.locator('.tool-button').evaluate(node=>getComputedStyle(node).backgroundColor),'rgba(0, 0, 0, 0)');
  assert((await page.locator('.tool-button').boundingBox()).height<=28);
  assert.equal(await page.locator('.thought-button').innerText(),'› 思考');
  assert(await page.locator('.block').count()<15,'collapsed thought must not create a large block tree');
  await page.evaluate(()=>window.emit({method:'acp.delta',payload:{sessionId:'group',turnId:'turn-1',messageId:'final',role:'assistant',offset:0,replace:true,text:'## 最终结果\n\n已完成'}}));
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('最终结果'));
  await page.evaluate(()=>{
    window.finalNode=[...document.querySelectorAll('.block')].find(node=>node.innerText.includes('最终结果'));
    window.groupState.session.status='idle';window.groupState.session.turn.status='completed';window.groupState.session.turn.finishedAt=64000;
    window.emit({method:'acp.state',payload:structuredClone(window.groupState)});
  });
  await page.waitForFunction(()=>document.querySelectorAll('.tool-button').length===0);
  assert.equal(await page.locator('.thought-button').count(),0);
  assert.equal(await page.locator('.activity-button').count(),1);
  assert.match(await page.locator('.activity-button').innerText(),/已完成 · 1 分 3 秒 · 1 项操作/);
  assert(!(await page.locator('#messages').innerText()).includes('正在检查文件'));
  assert.equal(await page.evaluate(()=>window.finalNode.isConnected),true,'completion must preserve final answer DOM');
  await page.locator('.activity-button').click();await page.waitForSelector('.tool-button');
  assert((await page.locator('#messages').innerText()).includes('正在检查文件'));
  await page.locator('.activity-button').click();await page.waitForFunction(()=>document.querySelectorAll('.tool-button').length===0);
  assert.deepEqual(errors,[]);
  console.log('ACP browser tests passed: history/virtualization/Markdown, compact trace rows, automatic turn folding, final answer DOM stability and expandable history.');
}finally{await browser.close();await new Promise(resolve=>server.close(resolve));}
