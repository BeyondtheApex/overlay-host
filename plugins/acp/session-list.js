import {el} from './settings.js';

// One server page at a time. Repeated state/plan events cannot grow the DOM.
export class SessionList {
  constructor(call,report,onSelect){
    this.call=call;this.report=report;this.onSelect=onSelect;this.kind='chat';this.archived=false;this.cursor=null;this.previous=[];this.items=[];this.generation=0;
    this.root=document.getElementById('sessions');this.filters=document.getElementById('session-collections');
    this.note=document.getElementById('session-list-status');this.pages=document.getElementById('session-pages');
    this.buttons=[['chat',false,'会话'],['ask',false,'Ask'],['ask',true,'归档']].map(([kind,archived,label])=>{
      const button=el('button',label,'quiet');button.type='button';button.onclick=()=>{this.kind=kind;this.archived=archived;this.cursor=null;this.previous=[];this.items=[];this.next=null;this.refresh();};
      this.filters.append(button);return {button,kind,archived,label};
    });
    for(const [label,action] of [['首页',()=>{this.cursor=null;this.previous=[];}],['上一页',()=>{this.cursor=this.previous.pop() ?? null;}],['下一页',()=>{this.previous.push(this.cursor);if(this.previous.length>256)this.previous.shift();this.cursor=this.next;}]] ){
      const button=el('button',label,'quiet');button.type='button';button.onclick=()=>{action();this.refresh();};this.pages.append(button);
    }
  }
  update(state){
    const changed=this.state?.current!==state.current;this.state=state;
    if(changed && state.session?.kind){this.kind=state.session.kind;this.archived=Boolean(state.session.archivedAt);this.cursor=null;this.previous=[];this.items=[];this.next=null;++this.generation;}
    if(!state.collection){this.items=state.sessions ?? [];this.next=null;this.draw();return;}
    this.counts=state.collection.counts;this.draw();
    if(this.revision!==state.collection.revision || changed){this.revision=state.collection.revision;clearTimeout(this.timer);this.timer=setTimeout(()=>this.refresh(),120);}
  }
  async refresh(){
    const generation=++this.generation;this.loading=true;this.draw();
    try{
      const result=await this.call('acp.session.list',{kind:this.kind,archived:this.archived,limit:50,...(this.cursor?{cursor:this.cursor}:{})});
      if(generation!==this.generation)return;
      this.items=result.sessions ?? [];this.next=result.collection?.nextCursor ?? null;this.counts=result.collection?.counts ?? this.counts;
    }catch(error){if(generation===this.generation)this.report(error);}
    finally{if(generation===this.generation){this.loading=false;this.draw();}}
  }
  draw(){
    for(const {button,kind,archived,label} of this.buttons){button.textContent=label+' '+(this.counts?.[archived?'archived':kind] ?? '');button.classList.toggle('selected',kind===this.kind&&archived===this.archived);}
    const waiting=new Set((this.state?.permissions ?? []).map(item=>item.sessionId));
    const signature=JSON.stringify([this.state?.current,this.kind,this.archived,this.items.map(s=>[s.id,s.title,s.status,s.turn?.interactionId,waiting.has(s.id)])]);
    if(signature!==this.signature){this.signature=signature;this.root.replaceChildren();
      for(const session of this.items){
        const row=el('div',undefined,'session-row'),button=el('button',session.title+(waiting.has(session.id)?' · 等待确认':session.status==='running'?' ···':''),'session'+(session.id===this.state?.current?' current':''));
        button.title=session.title;button.onclick=()=>this.call('acp.session.current.set',{sessionId:session.id}).then(this.onSelect).catch(this.report);row.append(button);
        if((session.kind ?? this.kind)==='ask'){
          const archive=el('button',this.archived?'恢复':'归档','quiet session-archive');archive.disabled=session.status==='running'||waiting.has(session.id)||Boolean(session.turn?.interactionId);
          archive.onclick=async()=>{archive.disabled=true;try{await this.call('acp.session.archive',{sessionId:session.id,archived:!this.archived});await this.refresh();}catch(error){this.report(error);archive.disabled=false;}};row.append(archive);
        }
        this.root.append(row);
      }
    }
    this.note.textContent=this.loading?'正在加载…':this.items.length?`本页 ${this.items.length} 个`:'此列表暂无会话';
    const [first,prev,next]=this.pages.children;first.disabled=this.loading||!this.cursor;prev.disabled=this.loading||!this.previous.length;next.disabled=this.loading||!this.next;
  }
}
