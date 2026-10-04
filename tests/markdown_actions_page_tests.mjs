import assert from 'node:assert/strict';
import http from 'node:http';
import {readFile} from 'node:fs/promises';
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
 await page.evaluate(()=>window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',markdown:'# Answer\n\n```js\nconst x = 17;\n```',autoScroll:false,interaction:window.action}]}}));
 await page.getByRole('link',{name:'自定义',exact:true}).click();await page.getByLabel('补充你的要求').fill('给完整代码');await page.getByRole('button',{name:'发送',exact:true}).click();
 assert.deepEqual(await page.evaluate(()=>window.submissions),[{id:'12345678-1234-1234-1234-123456789abc',choiceId:'1',values:{response:'给完整代码'}}]);
 await page.getByRole('button',{name:'复制',exact:true}).click();assert.equal(await page.evaluate(()=>window.copied),'const x = 17;\n');
 assert.equal(await page.locator('code .hljs-keyword').innerText(),'const');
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
 await page.evaluate(()=>{window.large=Array.from({length:200},(_,i)=>`## Section ${i}\n\nSome content here.\n\n`).join('');window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',markdown:window.large,autoScroll:false,status:'running'}]}});});
 await page.waitForSelector('h2');await page.evaluate(()=>{document.querySelector('.viewport').scrollTop=1000;window.firstHeading=document.querySelector('h2');window.headingTop=firstHeading.getBoundingClientRect().top;const selection=getSelection();const r=document.createRange();r.selectNodeContents(firstHeading);selection.removeAllRanges();selection.addRange(r);window.emit({method:'markdown-container.update',payload:{activeTab:'t',tabs:[{id:'t',markdown:window.large,autoScroll:false,status:'completed'}]}});});
 await page.waitForTimeout(80);assert(await page.evaluate(()=>firstHeading===document.querySelector('h2')));assert(Math.abs(await page.evaluate(()=>firstHeading.getBoundingClientRect().top-window.headingTop))<1,'status changes preserve the visual reading position within pixel rounding');assert.equal(await page.evaluate(()=>getSelection().toString()),'Section 0');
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
 assert.deepEqual(errors,[]);
 console.log('PASS Markdown highlighting, exact code copy, fallbacks, tab hover/focus close, stable DOM, action/diagram cleanup, forms, scroll and selection');
}finally{await browser.close();await new Promise(r=>server.close(r));}
