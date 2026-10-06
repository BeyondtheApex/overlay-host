// Variable-height rows: only the viewport and a small overscan stay mounted.
export class VirtualTranscript {
  constructor(pane, render, selectionChanged=()=>{}) {
    this.pane=pane;this.renderRow=render;this.selectionChanged=selectionChanged;this.rows=[];this.latestRows=[];this.heights=new Map();this.nodes=new Map();this.prefix=[0];this.follow=true;this.frame=0;
    this.locked=new Set();this.dragKey='';this.gaps=[];this.events=new AbortController();
    this.top=document.createElement('div');this.bottom=document.createElement('div');
    this.top.className=this.bottom.className='virtual-spacer';this.empty=document.createElement('div');this.empty.className='empty virtual-empty';this.empty.textContent='字幕将在这里实时出现';pane.replaceChildren(this.top,this.empty,this.bottom);
    this.observer=new ResizeObserver(entries=>{
      let dirty=false;
      for(const e of entries){const key=e.target.dataset.key,h=e.borderBoxSize?.[0]?.blockSize||e.target.getBoundingClientRect().height;if(key&&h>0&&Math.abs((this.heights.get(key)||120)-h)>1){this.heights.set(key,h);dirty=true;}}
      if(dirty){const anchor=this.anchor();this.measure();this.restore(anchor);this.schedule();}
    });
    this.resize=new ResizeObserver(()=>this.schedule());this.resize.observe(pane);
    const signal=this.events.signal;
    pane.addEventListener('scroll',()=>this.schedule(),{passive:true,signal});
    document.addEventListener('selectionchange',()=>this.updateSelection(),{signal});
    pane.addEventListener('pointerdown',event=>{
      if(event.button!==0||event.target.closest('button,input,select,textarea,a'))return;
      this.dragKey=event.target.closest('.utterance')?.dataset.key||'';
      if(this.dragKey){this.follow=false;this.updateSelection();}
    },{signal});
    const endDrag=()=>{if(this.dragKey){this.dragKey='';this.updateSelection();}};
    window.addEventListener('pointerup',endDrag,{signal});window.addEventListener('pointercancel',endDrag,{signal});window.addEventListener('blur',endDrag,{signal});
  }
  get holding(){return this.locked.size>0;}
  selectionKeys(){
    const keys=new Set(),selection=document.getSelection();
    if(selection?.rangeCount&&!selection.isCollapsed){
      const range=selection.getRangeAt(0);
      for(const [key,node] of this.nodes)if(range.intersectsNode(node))keys.add(key);
    }
    if(this.dragKey&&this.nodes.has(this.dragKey))keys.add(this.dragKey);
    return keys;
  }
  selectedText(){const s=document.getSelection();return s&&!s.isCollapsed&&this.selectionKeys().size?s.toString():'';}
  releaseSelection(){
    if(this.selectionKeys().size)document.getSelection()?.removeAllRanges();
    this.dragKey='';this.updateSelection();
  }
  updateSelection(schedule=true){
    const keys=this.selectionKeys();if(keys.size===this.locked.size&&[...keys].every(key=>this.locked.has(key)))return;
    const anchor=this.anchor(),wasHolding=this.holding;this.locked=keys;
    if(this.holding)this.follow=false;
    this.reconcileRows();this.pendingAnchor=anchor;
    if(wasHolding!==this.holding)this.selectionChanged(this.holding);
    if(schedule)this.schedule();
  }
  reconcileRows(){
    // Keep selected rows in their existing order, even if a late cloud result
    // supersedes them or the history limit removes them. Only the latest data is queued.
    const pinned=this.rows.map((row,index)=>({row,index})).filter(({row})=>this.locked.has(row.key));
    this.rows=this.latestRows.filter(row=>!this.locked.has(row.key));
    for(const {row,index} of pinned)this.rows.splice(Math.min(index,this.rows.length),0,row);
    const keys=new Set(this.rows.map(row=>row.key));for(const key of this.heights.keys())if(!keys.has(key))this.heights.delete(key);
    this.measure();
  }
  index(y){let l=0,r=this.rows.length;while(l<r){const m=(l+r)>>1;if(this.prefix[m+1]<=y)l=m+1;else r=m;}return l;}
  anchor(){const i=this.index(this.pane.scrollTop);return {key:this.rows[i]?.key,offset:this.pane.scrollTop-(this.prefix[i]||0)};}
  measure(){this.prefix=[0];for(const row of this.rows)this.prefix.push(this.prefix.at(-1)+(this.heights.get(row.key)||120));}
  restore(a){this.pendingAnchor=a;this.schedule();}
  setRows(rows,force=false,reset=false){
    if(reset)this.releaseSelection();else this.updateSelection(false);
    const a=this.anchor();this.latestRows=rows;this.reconcileRows();
    if(force)for(const n of this.nodes.values())n.dataset.renderVersion='';this.restore(a);
  }
  schedule(){if(!this.frame)this.frame=requestAnimationFrame(()=>{this.frame=0;this.paint();});}
  paint(){
    // Selection events can arrive after a scheduled render; read the live range first.
    this.updateSelection(false);
    this.empty.hidden=this.rows.length>0;
    const h=this.pane.clientHeight;let y=this.pane.scrollTop;
    if(this.follow)y=Math.max(0,this.prefix.at(-1)-h);
    else if(this.pendingAnchor){const i=this.rows.findIndex(r=>r.key===this.pendingAnchor.key);if(i>=0)y=this.prefix[i]+this.pendingAnchor.offset;}
    const restore=!!this.pendingAnchor;this.pendingAnchor=null;
    const from=Math.max(0,this.index(y)-8),to=Math.min(this.rows.length,this.index(y+h)+9);
    const indices=[];for(let i=0;i<this.rows.length;i++)if((i>=from&&i<to)||this.locked.has(this.rows[i].key))indices.push(i);
    const keep=new Set(indices.map(i=>this.rows[i].key));
    for(const [key,node] of this.nodes)if(!keep.has(key)){this.observer.unobserve(node);node.remove();this.nodes.delete(key);}
    this.top.style.height=this.prefix[indices[0]??0]+'px';this.bottom.style.height=(this.prefix.at(-1)-this.prefix[indices.length?indices.at(-1)+1:0])+'px';
    const children=[this.top];let previous=-1,gapCount=0;
    for(const i of indices){
      // Disjoint selected/visible rows need spacers, not thousands of mounted rows.
      if(previous>=0&&i>previous+1){let gap=this.gaps[gapCount];if(!gap){gap=document.createElement('div');gap.className='virtual-spacer';this.gaps.push(gap);}gap.style.height=(this.prefix[i]-this.prefix[previous+1])+'px';children.push(gap);gapCount++;}
      const row=this.rows[i];let node=this.nodes.get(row.key);
      if(!node){node=this.renderRow(row);this.nodes.set(row.key,node);this.observer.observe(node);}
      else if(!this.locked.has(row.key)&&node.dataset.renderVersion!==String(row.change))this.renderRow(row,node);
      if(!this.locked.has(row.key))node.dataset.renderVersion=String(row.change);
      children.push(node);previous=i;
    }
    while(this.gaps.length>gapCount)this.gaps.pop().remove();
    children.push(this.empty,this.bottom);
    // Moving a selected node also collapses Chromium's range. Move its neighbours instead.
    let next=null;for(let i=children.length-1;i>=0;i--){const node=children[i];if(node.nextSibling!==next&&!this.locked.has(node.dataset.key))this.pane.insertBefore(node,next);next=node;}
    if(this.follow)this.pane.scrollTop=this.pane.scrollHeight;else if(restore)this.pane.scrollTop=y;
  }
  destroy(){cancelAnimationFrame(this.frame);this.events.abort();this.observer.disconnect();this.resize.disconnect();}
}
