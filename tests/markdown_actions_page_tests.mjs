import assert from 'node:assert/strict';
import http from 'node:http';
import {readFile,mkdir} from 'node:fs/promises';
import {fileURLToPath} from 'node:url';
import {join,extname} from 'node:path';
import {chromium} from '../plugins/acp/node_modules/playwright/index.mjs';
const root=fileURLToPath(new URL('../plugins/markdown_container/',import.meta.url));
const server=http.createServer(async(req,res)=>{try{const path=join(root,req.url==='/'?'index.html':req.url.slice(1));res.setHeader('Content-Type',({'.js':'text/javascript','.css':'text/css','.html':'text/html'})[extname(path)]||'application/octet-stream');res.end(await readFile(path));}catch{res.writeHead(404);res.end();}});
await new Promise(r=>server.listen(0,'127.0.0.1',r));const browser=await chromium.launch({headless:true,channel:'msedge'});
try{
 const page=await browser.newPage({viewport:{width:720,height:480}});const errors=[];page.on('pageerror',e=>errors.push(e.message));
 await page.addInitScript(()=>{
  window.submissions=[];window.resolves=0;
  const id='12345678-1234-1234-1234-123456789abc';
  window.action={id,question:'你希望怎么处理？',status:'open',error:'',choices:[{id:'0',label:'解题',fields:[],href:`overlay-action://${id}/0`},{id:'1',label:'自定义',fields:[{name:'response',label:'补充你的要求',type:'string',required:true,maxLength:4000}],href:`overlay-action://${id}/1`}]};
  window.overlayHostBridge={subscribe(fn){window.emit=fn;return()=>{};},async request(n,a){if(n==='command-templates.action.resolve'){window.resolves++;return structuredClone(window.action);}if(n==='command-templates.action.submit'){window.submissions.push(a);window.action.status='submitted';return structuredClone(window.action);}return {};}};
  Object.defineProperty(navigator,'clipboard',{value:{writeText:async text=>{window.copied=text;}}});
 });
 await page.goto(`http://127.0.0.1:${server.address().port}`);
 await page.waitForFunction(()=>typeof window.emit==='function');
 // Verify viewport movement, manual pause, and explicit resume.
 await page.evaluate(()=>{
   window.scrollTab={id:'scroll-probe',autoScroll:true,scrollSpeed:18,scrollPause:1200,markdown:Array.from({length:80},(_,i)=>`## Paragraph ${i}\n\nReading content.\n\n`).join('')};
   window.emit({method:'markdown-container.update',payload:{activeTab:'scroll-probe',tabs:[window.scrollTab]}});
 });
 await page.waitForFunction(()=>document.querySelector('.viewport').scrollTop>8);
 await page.locator('.viewport').dispatchEvent('wheel',{deltaY:30});
 await page.waitForTimeout(100);const pausedTop=await page.locator('.viewport').evaluate(e=>e.scrollTop);
 await page.waitForTimeout(180);assert.equal(await page.locator('.viewport').evaluate(e=>e.scrollTop),pausedTop,'Manual interaction pauses actual scrolling');
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'scroll-probe',resumeToken:1,tabs:[window.scrollTab]}}));
 await page.waitForFunction(()=>document.querySelector('.viewport').scrollTop>8);
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',markdown:'# Answer\n\n```js\nconst x = 17;\n```',autoScroll:false,interaction:window.action}]}}));
 await page.getByRole('link',{name:'自定义',exact:true}).click();await page.getByLabel('补充你的要求').fill('给完整代码');await page.getByRole('button',{name:'发送',exact:true}).click();
 assert.deepEqual(await page.evaluate(()=>window.submissions),[{id:'12345678-1234-1234-1234-123456789abc',choiceId:'1',values:{response:'给完整代码'}}]);
 await page.getByRole('button',{name:'复制',exact:true}).click();assert.equal(await page.evaluate(()=>window.copied),'const x = 17;\n');
 assert.equal(await page.locator('code .hljs-keyword').innerText(),'const');
 // Independent blocks preserve earlier DOM/selection and isolate Markdown syntax.
 await page.evaluate(()=>{
   window.blocks=[{id:'one',markdown:'# First answer\n\n```js\nconst previous = 1;'}];
   window.emit({method:'markdown-container.update',payload:{activeTab:'blocks',tabs:[{id:'blocks',autoScroll:false,markdown:'',blocks:window.blocks}]}});
 });
 await page.waitForSelector('[data-block-id="one"] code');
 await page.evaluate(()=>{
   window.previousBlock=document.querySelector('[data-block-id="one"]');
   window.previousToken=previousBlock.querySelector('.hljs-keyword');
   const r=document.createRange();r.selectNodeContents(previousBlock.querySelector('h1'));getSelection().removeAllRanges();getSelection().addRange(r);
   window.blocks.push({id:'two',markdown:'# Second answer\n\nNew response.'});
   window.emit({method:'markdown-container.update',payload:{activeTab:'blocks',tabs:[{id:'blocks',autoScroll:false,markdown:'',blocks:window.blocks}]}});
 });
 await page.waitForSelector('[data-block-id="two"] h1');
 assert.equal(await page.locator('.markdown-block').count(),2);
 assert(await page.evaluate(()=>previousBlock===document.querySelector('[data-block-id="one"]')&&previousToken===previousBlock.querySelector('.hljs-keyword')),'Append preserves previously rendered Markdown');
 assert.equal(await page.evaluate(()=>getSelection().toString()),'First answer');
 assert.equal(await page.locator('[data-block-id="two"] h1').innerText(),'Second answer','Unclosed fences cannot swallow later blocks');
 await page.evaluate(()=>{window.blocks[1]={id:'two',markdown:'# Revised second answer'};window.emit({method:'markdown-container.update',payload:{activeTab:'blocks',tabs:[{id:'blocks',autoScroll:false,markdown:'',blocks:window.blocks}]}});});
 await page.waitForFunction(()=>document.querySelector('[data-block-id="two"] h1')?.textContent==='Revised second answer');
 assert.equal(await page.locator('.markdown-block').count(),2);
 const samples=[['c++','int main() { return 42; }'],['python','def answer():\n    return "hello"'],['c#','public class Answer {}'],['json','{"answer": 42}'],['html','<script>alert("test")</script>']];
 for(const [language,source] of samples){
  await page.evaluate(({language,source})=>window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',autoScroll:false,markdown:'```'+language+'\n'+source+'\n```'}]}}),{language,source});
  await page.waitForFunction(source=>document.querySelector('code.hljs')?.textContent===source+'\n',source);
  assert(await page.locator('code.hljs span').count()>0,`${language} highlights`);
  await page.locator('.code-block button').click();assert.equal(await page.evaluate(()=>window.copied),source+'\n');
 }
 for(const language of ['unknown-language','text','']){
  await page.evaluate(language=>window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',autoScroll:false,markdown:'```'+language+'\n<script>bad()</script>\n```'}]}}),language);
  await page.waitForFunction(()=>document.querySelector('pre code')?.textContent==='<script>bad()</script>\n'&&!document.querySelector('code.hljs'));
  assert.equal(await page.locator('article script').count(),0);
 }
 await page.evaluate(()=>{window.huge='const n = 1;\n'.repeat(4000);window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',autoScroll:false,markdown:'```js\n'+window.huge+'```'}]}});});
 await page.waitForFunction(()=>document.querySelector('pre code')?.textContent===window.huge&&!document.querySelector('code.hljs'));
 // Appending prose should keep an unchanged highlighted block and its token DOM.
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',autoScroll:false,markdown:'```js\nconst x = 1;\n```'}]}}));
 await page.waitForSelector('.hljs-keyword');
 await page.evaluate(()=>{window.token=document.querySelector('.hljs-keyword');window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',autoScroll:false,markdown:'```js\nconst x = 1;\n```\n\nMore output'}]}});});
 await page.waitForSelector('article p');assert(await page.evaluate(()=>window.token===document.querySelector('.hljs-keyword')));
 // Memoized content survives status-only events and preserves scrolling/selection.
 await page.evaluate(()=>{window.large=Array.from({length:200},(_,i)=>`## Section ${i}\n\nSome content here.\n\n`).join('');window.readingTab={id:'t',markdown:window.large,blocks:[{id:'answer',markdown:window.large}],autoScroll:false,status:'running'};window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[window.readingTab]}});});
 await page.waitForSelector('h2');await page.evaluate(()=>{document.querySelector('.viewport').scrollTop=1000;window.firstHeading=document.querySelector('h2');window.headingTop=firstHeading.getBoundingClientRect().top;const selection=getSelection();const r=document.createRange();r.selectNodeContents(firstHeading);selection.removeAllRanges();selection.addRange(r);window.readingTab.status='completed';window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[window.readingTab]}});});
 await page.waitForTimeout(80);assert(await page.evaluate(()=>firstHeading===document.querySelector('h2')));assert(Math.abs(await page.evaluate(()=>firstHeading.getBoundingClientRect().top-window.headingTop))<1,'status changes preserve the visual reading position within pixel rounding');assert.equal(await page.evaluate(()=>getSelection().toString()),'Section 0');
 // Clarification (including no answer text), continuation and optional footer
 // changes share keyed blocks without replacing the reader's existing DOM.
 await page.evaluate(()=>{window.originalAction=window.action;});
 for(const [index,mode] of ['clarify','running','followup','running','clarify'].entries()){
  const labels=mode==='followup'?['详细解释','检查边界','比较解法','自定义']:mode==='clarify'?['分析','翻译','自定义']:['取消'];
  await page.evaluate(({index,mode,labels})=>{
   const id='12345678-1234-1234-1234-123456789ac'+index;
   window.action={id,status:'open',question:mode==='clarify'?'具体怎么处理？':'',choices:labels.map((label,i)=>({id:String(i),label,href:`overlay-action://${id}/${i}`,fields:[]}))};
   if(index===0||mode==='running')window.readingTab.blocks.push({id:'branch-'+index,markdown:''});
   if(mode==='followup')window.readingTab.blocks.at(-1).markdown='# Subsequent answer\n\nComplete analysis.';
   Object.assign(window.readingTab,{status:mode==='clarify'?'waiting':mode==='followup'?'completed':'running',interaction:mode==='clarify'?window.action:null,controls:mode==='clarify'?[]:[window.action]});
   window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[window.readingTab]}});
  },{index,mode,labels});
  await page.locator(`.action-choices a[href="overlay-action://12345678-1234-1234-1234-123456789ac${index}/0"]`).waitFor();
  assert.deepEqual(await page.locator('.action-choices a').allTextContents(),labels);
  assert.equal(await page.locator('.action-group').count(),1,'only the current branch owns a footer');
  assert.equal(await page.locator('.delivery-status').count(),mode==='running'?1:0);
  assert(await page.evaluate(()=>firstHeading===document.querySelector('h2')),'branch changes preserve the previous answer DOM');
  assert.equal(await page.evaluate(()=>getSelection().toString()),'Section 0');
  assert(Math.abs(await page.evaluate(()=>firstHeading.getBoundingClientRect().top-window.headingTop))<1,'branch changes preserve reading position');
  assert.equal(await page.locator('.markdown-block').count(),index>=2?2:1,'empty clarification blocks do not erase existing answers');
 }
 await page.evaluate(()=>{window.action=window.originalAction;});
 // Links work as actual hyperlinks and fixed choices submit on the first click.
 await page.evaluate(()=>{window.action.status='open';window.emit({method:'markdown-container.update',payload:{activeTab:'link',tabs:[{id:'link',autoScroll:false,markdown:`[选择解题](${window.action.choices[0].href})`}]}});});
 await page.getByRole('link',{name:'选择解题'}).click();await page.waitForFunction(()=>window.submissions.length===2);assert.equal(await page.evaluate(()=>window.submissions[1].choiceId),'0');
 // Closing/switching a tab must unmount portals and stop its action polling.
 await page.evaluate(()=>{window.action.status='open';window.emit({method:'markdown-container.update',payload:{activeTab:'dialog',tabs:[{id:'dialog',autoScroll:false,markdown:`[自定义问题](${window.action.choices[1].href})`}]}});});
 await page.getByRole('link',{name:'自定义问题'}).click();await page.getByLabel('补充你的要求').waitFor();
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'empty',tabs:[{id:'empty',autoScroll:false,markdown:''}]}}));
 await page.getByRole('dialog').waitFor({state:'detached'});
 const resolves=await page.evaluate(()=>window.resolves);await page.waitForTimeout(1150);assert.equal(await page.evaluate(()=>window.resolves),resolves,'unmounted action stops polling');
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'diagram',tabs:[{id:'diagram',autoScroll:false,markdown:'```mermaid\ngraph TD\nA-->B\n```'}]}}));
 await page.waitForSelector('.mermaid svg');
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'diagram',tabs:[{id:'diagram',autoScroll:false,markdown:'```mermaid\ninvalid diagram syntax\n```'}]}}));
 await page.waitForSelector('.diagram-error');
 assert.equal(await page.locator('body > [id^="dmarkdown-mermaid-"]').count(),0,'failed diagrams do not leave render containers');
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'empty',tabs:[{id:'empty',autoScroll:false,markdown:''}]}}));
 await page.locator('.diagram-error').waitFor({state:'detached'});
 const toolbar=await browser.newPage({viewport:{width:720,height:52}});
 await toolbar.addInitScript(()=>{window.calls=[];window.overlayHostBridge={subscribe(fn){window.emit=fn;},async request(n,a){window.calls.push({n,a});}};});
 await toolbar.goto(`http://127.0.0.1:${server.address().port}/toolbar.html`);
 await toolbar.waitForFunction(()=>typeof window.emit==='function');
 await toolbar.evaluate(()=>{window.state={tabs:[{id:'a',title:'Alpha'},{id:'b',title:'Beta'}],activeTab:'a'};window.emit({method:'markdown-container.toolbar.update',payload:window.state});});
 const close=toolbar.getByRole('button',{name:'关闭 Beta'});
 assert.equal(await close.evaluate(e=>getComputedStyle(e).opacity),'0');
 await toolbar.getByRole('button',{name:'Beta',exact:true}).hover();assert.equal(await close.evaluate(e=>getComputedStyle(e).opacity),'1');
 await close.click();assert.deepEqual(await toolbar.evaluate(()=>window.calls.filter(c=>c.n!=='markdown-container.ready')),[{n:'markdown-container.tab.close',a:{tabId:'b'}}]);
 await toolbar.evaluate(()=>{window.state.tabs.pop();window.emit({method:'markdown-container.toolbar.update',payload:window.state});});
 assert.equal(await toolbar.locator('.tab').count(),1);
 await toolbar.mouse.move(0,0);await toolbar.getByRole('button',{name:'Alpha',exact:true}).focus();
 assert.equal(await toolbar.getByRole('button',{name:'关闭 Alpha'}).evaluate(e=>getComputedStyle(e).opacity),'1');
 await toolbar.evaluate(()=>{window.focused=document.activeElement;for(let i=0;i<50;i++)window.emit({method:'markdown-container.toolbar.update',payload:window.state});});
 assert(await toolbar.evaluate(()=>document.activeElement===window.focused));
 // Completed answers expose exactly four optional links after the article.
 const labels=['详细解释','有什么边界情况？','能换一种解法吗？','自定义'];
 for(let selected=0;selected<4;selected++){
  const before=await page.evaluate(()=>window.submissions.length);
  await page.evaluate(({labels,selected})=>{
   const id='12345678-1234-1234-1234-123456789ab'+selected;
   window.action={id,status:'open',question:'继续探索',choices:labels.map((label,i)=>({id:String(i),label,href:`overlay-action://${id}/${i}`,fields:i===3?[{name:'response',label:'继续提问或补充要求',type:'string',required:true,maxLength:4000}]:[]}))};
   window.emit({method:'markdown-container.update',payload:{activeTab:'followup-'+selected,tabs:[{id:'followup-'+selected,autoScroll:false,status:'completed',markdown:'# 完整答案\n\n这里是已经完成的分析结果。',controls:[window.action],interaction:null}]}});
  },{labels,selected});
  await page.locator(`.action-choices a[href="overlay-action://12345678-1234-1234-1234-123456789ab${selected}/0"]`).waitFor();
  assert.deepEqual(await page.locator('.action-choices a').allTextContents(),labels);
  assert.equal(await page.locator('.action-group').count(),1);assert.equal(await page.locator('.delivery-status').count(),0);
  assert.equal(await page.getByRole('link',{name:'继续提问',exact:true}).count(),0);
  assert(await page.evaluate(()=>document.querySelector('.action-group').getBoundingClientRect().top>document.querySelector('h1').getBoundingClientRect().bottom));
  assert.equal(await page.evaluate(()=>window.submissions.length),before,'showing suggestions does not submit another prompt');
  if(selected===0){const artifacts=fileURLToPath(new URL('../build/',import.meta.url));await mkdir(artifacts,{recursive:true});await page.screenshot({path:join(artifacts,'ask-followup-links.png')});}
  await page.getByRole('link',{name:labels[selected],exact:true}).click();
  if(selected===3){
   assert.equal(await page.evaluate(()=>window.submissions.length),before,'custom opens an editor before submitting');
   await page.getByLabel('继续提问或补充要求').fill('请补充一个具体例子');
   await page.getByRole('button',{name:'发送',exact:true}).click();
  }
  await page.waitForFunction(before=>window.submissions.length===before+1,before);
  const submission=await page.evaluate(()=>window.submissions.at(-1));assert.equal(submission.choiceId,String(selected));
  if(selected===3)assert.deepEqual(submission.values,{response:'请补充一个具体例子'});
 }
 assert.deepEqual(errors,[]);
 console.log('PASS Markdown blocks, highlighting, exact code copy, fallbacks, tab hover/focus close, stable DOM, action/diagram cleanup, forms, scroll and selection');
}finally{await browser.close();await new Promise(r=>server.close(r));}
