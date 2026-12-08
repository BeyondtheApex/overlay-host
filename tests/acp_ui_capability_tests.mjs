import assert from 'node:assert/strict';
import http from 'node:http';
import {readFile,mkdir} from 'node:fs/promises';
import {fileURLToPath} from 'node:url';
import {join,extname} from 'node:path';
import {chromium} from '../plugins/acp/node_modules/playwright/index.mjs';
const root=fileURLToPath(new URL('../plugins/acp/',import.meta.url));
const server=http.createServer(async(req,res)=>{try{const file=join(root,req.url==='/'?'index.html':req.url.slice(1));const body=await readFile(file);res.setHeader('Content-Type',({'.js':'text/javascript','.mjs':'text/javascript','.css':'text/css','.html':'text/html'})[extname(file)] || 'text/plain');res.end(body);}catch{res.writeHead(404);res.end();}});
await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
const browser=await chromium.launch({headless:true,channel:'msedge'});
try{
  const page=await browser.newPage({viewport:{width:760,height:620}}),errors=[];page.on('pageerror',error=>errors.push(error.message));
  const pick=async(label,name)=>{await page.getByRole('combobox',{name:label,exact:true}).click();await page.locator('.choice-option').filter({hasText:name}).first().click();};
  await page.addInitScript(()=>{
    const session={id:'s',title:'Agent 工作区',cwd:'G:\\ai',additionalDirectories:[],tools:[],status:'idle',connection:'ready',messageCount:3,agentSessionId:'remote',agent:{protocolVersion:1,agentInfo:{name:'test-agent',version:'1.0'},agentCapabilities:{loadSession:true,sessionCapabilities:{list:{},fork:{},delete:{},additionalDirectories:{}},promptCapabilities:{image:true,embeddedContext:true}},authMethods:[]},configOptions:[{id:'model',name:'模型',type:'select',currentValue:'a',options:[{group:'r',name:'推荐模型',options:[{value:'a',name:'Model A'},{value:'b',name:'Model B'}]}]},{id:'reasoning',name:'推理强度',type:'select',currentValue:'high',options:[{value:'low',name:'Low'},{value:'high',name:'High'}]},{id:'fast',name:'快速模式',type:'boolean',currentValue:false}],availableCommands:[{name:'help',description:'Help',input:{hint:'帮助主题'}}],plan:[{content:'核查工作目录与权限',status:'completed'},{content:'运行任务并核对输出',status:'in_progress'}],usage:{used:1000,size:20000}};
    const state={current:'s',session,sessions:[session],permissions:[],clientCapabilities:{session:{configOptions:{boolean:{}}}}};
    window.state=state;window.calls=[];window.messages=[{id:'user',role:'user',content:'检查配置，然后执行一条安全命令。'},{id:'thought',role:'thought',content:'private reasoning '.repeat(5000)},{id:'tool',role:'tool',content:'查看项目目录 · completed',toolSummary:{revision:1,status:'completed',kind:'execute'}},{id:'answer',role:'assistant',content:'## 检查完成\n\n工作目录是 `G:\\ai`。可在右上角 **设置** 中切换模型、权限模式并选择工具。\n\n- 会话配置来自 Agent\n- 命令输出可单独展开'}];
    window.overlayHostBridge={subscribe(fn){window.emit=fn;}};
    window.overlay={host:{async call(name,args={}){
      window.calls.push({name,args});
      if(name==='acp.page.ready')return structuredClone(state);
      if(name==='acp.session.history')return {sessionId:'s',start:0,total:window.messages.length,messages:structuredClone(window.messages)};
      if(name==='acp.session.option.set'){session.configOptions.find(x=>x.id===args.configId).currentValue=args.value;if(args.configId==='model')session.configOptions[1].currentValue='low';window.emit({method:'acp.state',payload:structuredClone(state)});return {sessionId:'s'};}
      if(name==='acp.tools.catalog')return {tools:[{name:'overlay.view.move',summary:'移动视图'},{name:'overlay.view.resize',summary:'调整尺寸'}]};
      if(name==='acp.message.details')return {tool:{title:'查看项目目录',status:'completed',kind:'execute',rawInput:{command:'Get-ChildItem'},_meta:{terminal_exit:{exit_code:0}}},output:'file-a.txt\nfile-b.txt\n',start:0,end:22,total:22,dropped:0,revision:1};
      if(name==='acp.config.get')return {command:'node',args:['codex-acp'],cwd:'G:\\ai',env:{CODEX_HOME:'D:\\codex-deepseek',DEEPSEEK_API_KEY:'test-only-secret'},width:760,height:620,requestTimeoutMs:30000,turnTimeoutMs:1800000};
      if(name==='acp.provider.get')return {kind:'codex',home:'D:\\codex-deepseek',webSearch:'inherit',fileWebSearch:'disabled',initialMode:'inherit'};
      if(name==='acp.remote.list')return {sessions:[{sessionId:'saved',cwd:'G:\\ai',title:'昨天的任务'}]};
      if(name==='acp.session.configure')Object.assign(session,args);
      return {};
    }}};
  });
  await page.goto(`http://127.0.0.1:${server.address().port}`);
  await page.waitForFunction(()=>document.querySelector('#messages').innerText.includes('检查完成'));
  const bounds=await page.evaluate(()=>({prompt:document.querySelector('#prompt').getBoundingClientRect().toJSON(),messages:document.querySelector('#messages').getBoundingClientRect().toJSON(),width:innerWidth,height:innerHeight}));
  assert.equal(bounds.prompt.bottom,620,'no unused bottom grid row');assert(bounds.messages.width>730,'sidebar initially collapsed');assert(bounds.messages.height>360);
  assert.equal(await page.locator('.activity-button').count(),1);assert.equal(await page.locator('.thought-button').count(),0,'finished work is folded as one turn');
  await page.locator('.activity-button').click();
  await page.locator('.thought-button').waitFor();
  assert.equal(await page.locator('.thought-button').count(),1);assert(!await page.locator('#messages').innerText().then(text=>text.includes('private reasoning')),'thought stream starts folded');
  assert(await page.locator('.block').count()<25);
  await page.locator('#settings').click();await pick('模型','Model B');
  await page.waitForFunction(()=>document.querySelector('[data-config-id="reasoning"]').value==='low');
  await page.getByLabel('快速模式',{exact:true}).check();
  await page.getByLabel('会话名称',{exact:true}).fill('未保存的编辑');
  await page.evaluate(()=>{window.state.session.usage.used+=1;window.emit({method:'acp.state',payload:structuredClone(window.state)});});
  assert.equal(await page.getByLabel('会话名称',{exact:true}).inputValue(),'未保存的编辑','stream state does not erase form drafts');
  await page.getByRole('button',{name:'选择工具',exact:true}).click();assert.equal(await page.locator('.tool-picker input:checked').count(),0,'no implicit tool exposure');
  await page.getByLabel('overlay.view.move').check();await page.getByRole('button',{name:'保存会话设置',exact:true}).click();
  assert.deepEqual(await page.evaluate(()=>window.calls.findLast(x=>x.name==='acp.session.configure').args.tools),['overlay.view.move']);
  await page.getByRole('button',{name:'Agent 启动',exact:true}).click();await page.getByLabel('网页搜索',{exact:true}).waitFor();
  assert.equal(await page.getByLabel('网页搜索',{exact:true}).evaluate(el=>el.value),'inherit');
  await page.locator('summary').filter({hasText:'环境变量'}).click();assert.equal(await page.locator('input[type=password]').count(),1);assert(!await page.locator('#drawer-content').innerText().then(x=>x.includes('test-only-secret')));
  await page.getByRole('button',{name:'能力',exact:true}).click();assert(await page.locator('#drawer-content').innerText().then(x=>x.includes('客户端文件 / 终端服务')));
  await page.locator('#drawer-close').click();await page.locator('.tool-button').click();await page.waitForFunction(()=>document.querySelector('#drawer-content').innerText.includes('file-a.txt'));
  await page.getByText('输入参数',{exact:true}).click();await page.waitForFunction(()=>document.querySelector('#drawer-content').innerText.includes('Get-ChildItem'));
  await page.locator('#drawer-close').click();
  await pick('Agent 斜杠指令','/help');assert.equal(await page.locator('#input').inputValue(),'/help ');
  await page.locator('#input').fill('');
  for(const size of [{width:360,height:300},{width:760,height:620},{width:1200,height:800}]){
    await page.setViewportSize(size);await page.waitForTimeout(50);const geometry=await page.evaluate(()=>({scroll:document.documentElement.scrollWidth,width:innerWidth,bottom:document.querySelector('#prompt').getBoundingClientRect().bottom,sendRight:document.querySelector('#send').getBoundingClientRect().right,height:innerHeight}));assert(geometry.scroll<=size.width);assert.equal(geometry.bottom,size.height);assert(geometry.sendRight<=size.width,'send button remains reachable');
  }
  // Long Agent command descriptions must stay inside a dark DOM popup, not a
  // native CEF dropdown with unconstrained width or system colors.
  await page.evaluate(()=>{window.state.session.availableCommands=Array.from({length:70},(_,i)=>({name:'command-'+i,description:'Detailed instruction '.repeat(90)}));window.emit({method:'acp.state',payload:structuredClone(window.state)});});
  await page.setViewportSize({width:360,height:300});await page.waitForTimeout(100);await page.locator('#slash').click();
  assert.equal(await page.locator('select').count(),0);
  const popup=await page.locator('.choice-popup').boundingBox();assert(popup.x>=0 && popup.y>=0 && popup.x+popup.width<=360 && popup.y+popup.height<=300);
  await page.getByLabel('搜索选项').fill('command-69');assert.equal(await page.getByRole('option').count(),1);await page.getByLabel('搜索选项').press('Enter');assert.equal(await page.locator('#input').inputValue(),'/command-69 ');
  await page.locator('#slash').click();await page.getByLabel('搜索选项').press('Escape');assert.equal(await page.locator('.choice-popup').count(),0);
  await page.locator('#input').fill('');
  // Paste through the same ClipboardEvent path CEF uses. OS clipboard contents
  // are never overwritten by this browser regression test.
  const pasteImage=()=>page.evaluate(()=>{
    const bytes=Uint8Array.from(atob('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aH7kAAAAASUVORK5CYII='),c=>c.charCodeAt(0));
    const data=new DataTransfer();data.items.add(new File([bytes],'pasted.png',{type:'image/png'}));
    const event=new ClipboardEvent('paste',{bubbles:true,cancelable:true,clipboardData:data});document.querySelector('#input').dispatchEvent(event);return event.defaultPrevented;
  });
  const before=await page.evaluate(()=>window.calls.filter(call=>call.name==='acp.prompt').length);
  assert.equal(await pasteImage(),true);await page.waitForFunction(()=>document.querySelector('#attachments img')?.naturalWidth===1 && !document.querySelector('#send').disabled);
  assert.equal(await page.evaluate(()=>window.calls.filter(call=>call.name==='acp.prompt').length),before,'paste never auto-submits');
  await page.getByRole('button',{name:'移除附件 pasted.png',exact:true}).click();assert.equal(await page.locator('#attachments img').count(),0);
  await pasteImage();await page.waitForFunction(()=>!document.querySelector('#send').disabled);await page.locator('#send').click();
  const sent=await page.evaluate(()=>window.calls.findLast(call=>call.name==='acp.prompt').args);assert.equal(sent.attachments[0].kind,'image');assert(sent.attachments[0].data.startsWith('iVBOR'));assert(!('previewUrl' in sent.attachments[0]));assert(!('loading' in sent.attachments[0]));assert(!('text' in sent),'image-only send does not invent a prompt');
  await page.waitForFunction(()=>document.querySelector('#attachments').children.length===0);
  assert.equal(await page.evaluate(()=>{const data=new DataTransfer();data.setData('text/plain','normal text');const event=new ClipboardEvent('paste',{bubbles:true,cancelable:true,clipboardData:data});document.querySelector('#input').dispatchEvent(event);return event.defaultPrevented;}),false,'ordinary text paste stays native');
  await page.evaluate(()=>{window.state.session.agent.agentCapabilities.promptCapabilities.image=false;window.emit({method:'acp.state',payload:structuredClone(window.state)});});
  await pasteImage();await page.waitForFunction(()=>document.querySelector('#error span').textContent.includes('图片'));assert.equal(await page.locator('#attachments img').count(),0,'unsupported images report an error');
  await page.evaluate(()=>{window.state.session.agent.agentCapabilities.promptCapabilities.image=true;window.emit({method:'acp.state',payload:structuredClone(window.state)});});await page.locator('#dismiss-error').click();
  await page.setViewportSize({width:760,height:620});
  await mkdir('D:/overlay-acp-ui-20261004',{recursive:true});await page.screenshot({path:'D:/overlay-acp-ui-20261004/conversation.png'});
  await page.locator('#settings').click();await page.screenshot({path:'D:/overlay-acp-ui-20261004/settings.png'});
  assert.deepEqual(errors,[]);
  console.log('ACP UI tests passed: bounded DOM pickers, search/keyboard, image paste/preview/remove/send, no automatic submit, text paste, capability gating, compact layouts, settings and tools.');
}finally{await browser.close();await new Promise(resolve=>server.close(resolve));}
