// Data-only composition. These are shortcut steps, not registered commands.
const result=path=>({$result:path}),literal=value=>({$literal:value});
export function questionSteps(config,source='latest',input={}) {
  const target=source==='window'?'foreground':input.target??config.screenTarget;
  const title=config.title==='剪贴板问答'&&['screen','window'].includes(source)
    ?target==='foreground'?'窗口问答':'屏幕问答':config.title;
  const capture=['screen','window'].includes(source)
    ?{command:'system.screenshot',args:{target,maxImageDimension:config.maxImageDimension}}
    :{command:'overlay.clipboard.export',args:{...(source==='item'?{id:input.id}:{}),maxImageDimension:config.maxImageDimension}};
  const steps=[{...capture,saveAs:'source',onError:[{command:'overlay.buffer.release',args:{ids:result('source.bufferIds'),ignoreMissing:true}}]}];
  let sessionId;
  if(config.sessionMode==='new') {
    steps.push({command:'acp.session.create',args:{kind:'ask',makeCurrent:false,title,tools:literal(config.tools)},saveAs:'session'});
    sessionId=result('session.sessionId');
  } else {
    if(config.sessionMode==='current') {
      steps.push({command:'acp.session.current.get',args:{},saveAs:'session'});
      sessionId=result('session.sessionId');
    } else sessionId=config.sessionId;
    steps.push({command:'acp.session.configure',args:{sessionId,tools:literal(config.tools)}});
  }
  // Quote nested delivery templates once; the sequence must not interpret
  // their $input bindings before ACP has session/turn/answer values.
  const delivery=Object.fromEntries(Object.entries(config.delivery).filter(([key])=>key!=='context').map(([key,value])=>[key,literal(value)]));
  delivery.context={...Object.fromEntries(Object.entries(config.delivery.context??{}).map(([key,value])=>[key,literal(value)])),
    tabId:sessionId,title,source:result('source.metadata')};
  steps.push({command:'acp.prompt',args:{sessionId,text:input.text??config.prompt,attachments:result('source.attachments'),delivery},saveAs:'answer'});
  return steps;
}
export function questionBindings(config) {
  return [['latest',65,'询问最近剪贴板'],['screen',83,'静默截屏并询问 AI'],['window',87,'截取当前焦点窗口并询问 AI']]
    .map(([source,key,name])=>({id:'clipboard-actions.ask-'+source,name,key,modifiers:6,context:'global',mode:'press',steps:questionSteps(config,source)}));
}
