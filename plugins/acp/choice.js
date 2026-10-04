// DOM-only picker: CEF OSR must never create a native select popup outside View.
let opened,sequence=0;
export function closeChoice(){opened?.();}
export function choice(items=[],value='',placeholder='请选择'){
  const button=document.createElement('button');button.type='button';button.className='choice';button.setAttribute('role','combobox');button.setAttribute('aria-haspopup','listbox');button.setAttribute('aria-expanded','false');
  let options=items,current=value;
  const flatten=()=>options.flatMap(group=>group.options?group.options.map(item=>({...item,group:group.name || group.group})): [group]);
  const refresh=()=>{button.textContent=flatten().find(item=>item.value===current)?.name || placeholder;};
  Object.defineProperty(button,'value',{get:()=>current,set:value=>{current=value;refresh();}});
  button.setOptions=(items,value=current)=>{if(button.getAttribute('aria-expanded')==='true')closeChoice();options=items;current=value;refresh();};
  const open=()=>{
    if(button.disabled)return;if(button.getAttribute('aria-expanded')==='true'){closeChoice();return;}closeChoice();
    const panel=document.createElement('div');panel.className='choice-popup';
    const search=document.createElement('input');search.placeholder='搜索选项…';search.setAttribute('aria-label','搜索选项');search.autocomplete='off';
    const list=document.createElement('div');list.className='choice-list';list.id='choice-list-'+(++sequence);list.setAttribute('role','listbox');list.setAttribute('aria-label',button.getAttribute('aria-label') || placeholder);
    panel.append(search,list);(button.closest('dialog[open]') || document.body).append(panel);
    button.setAttribute('aria-expanded','true');button.setAttribute('aria-controls',list.id);
    const abort=new AbortController(),on=(target,event,handler,extra={})=>target.addEventListener(event,handler,{signal:abort.signal,...extra});
    let filtered=[],index=0;
    const close=(focus=false)=>{abort.abort();observer.disconnect();panel.remove();button.setAttribute('aria-expanded','false');button.removeAttribute('aria-controls');if(opened===close)opened=null;if(focus && button.isConnected)button.focus();};opened=close;
    const observer=new MutationObserver(()=>{if(!button.isConnected || button.disabled || (button.closest('dialog') && !button.closest('dialog').open))close();});observer.observe(document.body,{subtree:true,childList:true,attributes:true,attributeFilter:['disabled','open']});
    const position=()=>{
      const rect=button.getBoundingClientRect(),margin=8,width=Math.min(Math.max(rect.width,300),innerWidth-margin*2),below=innerHeight-rect.bottom-margin,above=rect.top-margin;
      const down=below>=Math.min(300,above),space=Math.max(0,down?below:above),height=Math.min(360,space);
      panel.style.width=width+'px';panel.style.maxHeight=height+'px';panel.style.left=Math.max(margin,Math.min(rect.left,innerWidth-width-margin))+'px';const actualHeight=panel.getBoundingClientRect().height;panel.style.top=(down?rect.bottom+4:Math.max(margin,rect.top-actualHeight-4))+'px';
    };
    const highlight=()=>{[...list.querySelectorAll('[role=option]')].forEach((row,i)=>row.classList.toggle('highlighted',i===index));list.querySelectorAll('[role=option]')[index]?.scrollIntoView({block:'nearest'});};
    const pick=i=>{const item=filtered[i];if(!item)return;current=item.value;refresh();close(true);button.dispatchEvent(new Event('change',{bubbles:true}));};
    const render=()=>{
      const query=search.value.toLocaleLowerCase();filtered=flatten().filter(item=>[item.name,item.value,item.description,item.group].join(' ').toLocaleLowerCase().includes(query));list.replaceChildren();index=Math.max(0,filtered.findIndex(item=>item.value===current));let group;
      filtered.forEach((item,i)=>{
        if(item.group && group!==item.group){group=item.group;const label=document.createElement('div');label.className='choice-group';label.textContent=group;list.append(label);}
        const row=document.createElement('button');row.type='button';row.className='choice-option';row.setAttribute('role','option');row.setAttribute('aria-selected',String(item.value===current));row.tabIndex=-1;
        const title=document.createElement('span');title.textContent=(item.value===current?'✓ ':'')+(item.name || item.value);row.append(title);
        if(item.description){const description=document.createElement('small');description.textContent=item.description;row.append(description);}
        row.onclick=()=>pick(i);list.append(row);
      });
      if(!filtered.length){const empty=document.createElement('p');empty.textContent='没有匹配的选项';empty.className='hint';list.append(empty);}position();highlight();
    };
    on(search,'input',render);
    on(panel,'keydown',event=>{if(['ArrowDown','ArrowUp','Home','End'].includes(event.key)){event.preventDefault();index=event.key==='Home'?0:event.key==='End'?filtered.length-1:Math.max(0,Math.min(filtered.length-1,index+(event.key==='ArrowDown'?1:-1)));highlight();}else if(event.key==='Enter' && !event.isComposing){event.preventDefault();pick(index);}else if(event.key==='Escape'){event.preventDefault();event.stopPropagation();close(true);}else if(event.key==='Tab')close(true);});
    on(document,'pointerdown',event=>{if(!panel.contains(event.target) && !button.contains(event.target))close();},{capture:true});
    on(window,'resize',()=>close());on(document,'scroll',event=>{if(!panel.contains(event.target))close();},{capture:true});
    render();search.focus();
  };
  button.onclick=open;button.onkeydown=event=>{if(['ArrowDown','ArrowUp'].includes(event.key)){event.preventDefault();open();}};refresh();return button;
}
