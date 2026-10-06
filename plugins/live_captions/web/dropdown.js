// Selects retain form values only. The button and list are rendered inside the page,
// avoiding CEF's separate native popup surface. One shared list exists while open.
const controls=new Map();
let opened=null;

function close(){
  if(!opened)return;
  const {button,menu,events,observer}=opened;opened=null;
  events.abort();observer.disconnect();menu.remove();
  button.setAttribute('aria-expanded','false');button.removeAttribute('aria-activedescendant');
}
function sync(select){
  const control=controls.get(select);if(!control)return;
  control.text.textContent=select.selectedOptions[0]?.textContent||'请选择';
  control.button.disabled=select.disabled;
  if(opened?.select===select)close();
}
function highlight(index){
  const state=opened;if(!state||index<0||index>=state.options.length||state.active===index)return;
  state.active=index;
  state.rows.forEach((row,i)=>row.classList.toggle('active',i===index));
  const row=state.rows[index];state.button.setAttribute('aria-activedescendant',row.id);
  // Scroll only the list, never the settings form behind it.
  const top=row.offsetTop,bottom=top+row.offsetHeight;
  if(top<state.menu.scrollTop)state.menu.scrollTop=top;
  else if(bottom>state.menu.scrollTop+state.menu.clientHeight)state.menu.scrollTop=bottom-state.menu.clientHeight;
}
function choose(index){
  const state=opened,option=state?.options[index];if(!option||state.button.matches(':disabled'))return;
  const changed=state.select.value!==option.value;
  state.select.value=option.value;close();sync(state.select);
  if(changed){state.select.dispatchEvent(new Event('input',{bubbles:true}));state.select.dispatchEvent(new Event('change',{bubbles:true}));}
  state.button.focus({preventScroll:true});
}
function open(select){
  const {button}=controls.get(select);if(button.matches(':disabled'))return;
  close();
  const options=[...select.options].filter(o=>!o.disabled&&!o.hidden);if(!options.length)return;
  const menu=document.createElement('div');menu.className='dropdown-menu';menu.id=button.getAttribute('aria-controls');menu.setAttribute('role','listbox');
  menu.setAttribute('aria-label',button.getAttribute('aria-label'));
  const rows=options.map((option,i)=>{
    const row=document.createElement('div');row.className='dropdown-option';row.id=menu.id+'-'+i;row.dataset.value=option.value;
    row.setAttribute('role','option');row.setAttribute('aria-selected',String(option.selected));row.textContent=option.textContent;menu.append(row);return row;
  });
  const events=new AbortController(),observer=new MutationObserver(()=>close());
  opened={select,button,menu,options,rows,events,observer,active:-1,search:'',typedAt:0};
  // Watch only this control's ancestors while open, not the whole form on scroll.
  for(let el=select;el;el=el.parentElement)observer.observe(el,{attributes:true,attributeFilter:['disabled','hidden']});
  document.body.append(menu);
  const rect=button.getBoundingClientRect(),gap=5,margin=8,width=Math.min(Math.max(rect.width,160),innerWidth-margin*2);
  menu.style.width=width+'px';menu.style.left=Math.max(margin,Math.min(rect.left,innerWidth-width-margin))+'px';
  const below=innerHeight-rect.bottom-gap-margin,above=rect.top-gap-margin;
  const desired=Math.min(menu.scrollHeight+2,280),up=below<desired&&above>below;
  menu.style.maxHeight=Math.max(0,Math.min(280,up?above:below))+'px';
  menu.style.top=(up?rect.top-gap-menu.getBoundingClientRect().height:rect.bottom+gap)+'px';
  button.setAttribute('aria-expanded','true');button.focus({preventScroll:true});
  highlight(Math.max(0,options.findIndex(o=>o.selected)));
  menu.addEventListener('pointerdown',e=>e.preventDefault());
  menu.addEventListener('pointermove',e=>{const row=e.target.closest('[role=option]');if(row)highlight(rows.indexOf(row));});
  menu.addEventListener('click',e=>{const row=e.target.closest('[role=option]');if(row)choose(rows.indexOf(row));});
  const outside=e=>{if(!menu.contains(e.target)&&!button.contains(e.target))close();};
  document.addEventListener('pointerdown',outside,{capture:true,signal:events.signal});
  document.addEventListener('focusin',outside,{signal:events.signal});
  document.addEventListener('scroll',e=>{if(!menu.contains(e.target))close();},{capture:true,passive:true,signal:events.signal});
  window.addEventListener('resize',close,{signal:events.signal});
  window.addEventListener('blur',close,{signal:events.signal});
  document.addEventListener('visibilitychange',()=>{if(document.hidden)close();},{signal:events.signal});
}
function keyboard(event,select){
  const key=event.key,control=controls.get(select);if(control.button.matches(':disabled'))return;
  if(key==='Escape'||(event.altKey&&key==='ArrowUp')){if(opened){event.preventDefault();event.stopPropagation();close();}return;}
  if(key==='Tab'){close();return;}
  if(event.ctrlKey||event.metaKey||event.isComposing)return;
  if(['ArrowDown','ArrowUp','Home','End','Enter',' '].includes(key)){
    event.preventDefault();const wasOpen=opened?.select===select;
    if(!wasOpen)open(select);if(!opened)return;
    if(key==='Home')highlight(0);
    else if(key==='End')highlight(opened.options.length-1);
    else if((key==='Enter'||key===' ')&&wasOpen)choose(opened.active);
    else if(wasOpen&&(key==='ArrowDown'||key==='ArrowUp'))highlight(Math.max(0,Math.min(opened.options.length-1,opened.active+(key==='ArrowDown'?1:-1))));
    return;
  }
  if(key.length===1&&!event.altKey){
    event.preventDefault();if(opened?.select!==select)open(select);if(!opened)return;
    const now=performance.now();opened.search=(now-opened.typedAt<700?opened.search:'')+key.toLocaleLowerCase();opened.typedAt=now;
    let index=opened.options.findIndex(o=>o.textContent.trim().toLocaleLowerCase().startsWith(opened.search));
    if(index<0){opened.search=key.toLocaleLowerCase();index=opened.options.findIndex(o=>o.textContent.trim().toLocaleLowerCase().startsWith(opened.search));}
    highlight(index);
  }
}
export function initDropdowns(){
  for(const select of document.querySelectorAll('select')){
    if(controls.has(select))continue;
    const button=document.createElement('button'),text=document.createElement('span');
    button.type='button';button.id=select.id+'-trigger';button.className='dropdown-trigger';button.setAttribute('role','combobox');
    button.setAttribute('aria-haspopup','listbox');button.setAttribute('aria-expanded','false');button.setAttribute('aria-controls',select.id+'-list');
    const label=select.closest('label');button.setAttribute('aria-label',select.getAttribute('aria-label')||label?.querySelector('span')?.textContent||select.id);
    if(label)label.htmlFor=button.id;
    text.className='dropdown-value';button.append(text);select.after(button);
    select.hidden=true;select.tabIndex=-1;select.setAttribute('aria-hidden','true');
    controls.set(select,{button,text});sync(select);
    select.addEventListener('change',()=>sync(select));
    button.addEventListener('click',()=>{if(opened?.select===select)close();else open(select);});
    button.addEventListener('keydown',e=>keyboard(e,select));
  }
}
export function refreshDropdowns(){for(const select of controls.keys())sync(select);}
