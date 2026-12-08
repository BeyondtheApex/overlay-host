const field=(type,description,extra={})=>({type,description,...extra});
const object=properties=>({type:'object',properties,additionalProperties:false});
export const listSchema=object({
  kind:field('string','Session collection; defaults to chat.',{enum:['chat','ask']}),
  archived:field('boolean','List archived entries instead of active entries; defaults to false.'),
  limit:field('integer','Maximum summaries in one page; defaults to 50.',{minimum:1,maximum:100}),
  cursor:field('string','Opaque nextCursor from the same collection and archive filter.',{maxLength:1024}),
});
export const defaultPolicy={enabled:true,archiveAfterDays:7,maxActive:100,deleteAfterDays:0,maxArchived:0,intervalMinutes:60};
export const policySchema=object({
  enabled:field('boolean','Run periodic local Ask maintenance.'),
  archiveAfterDays:field('integer','Archive inactive Ask sessions after this many days; 0 disables age archiving.',{minimum:0,maximum:3650}),
  maxActive:field('integer','Keep this many recent active Ask sessions; 0 disables the count limit.',{minimum:0,maximum:100000}),
  deleteAfterDays:field('integer','Permanently delete local Ask archives after this many days; 0 disables automatic deletion.',{minimum:0,maximum:3650}),
  maxArchived:field('integer','Keep this many Ask archives, deleting older excess entries; 0 disables this deletion limit.',{minimum:0,maximum:1000000}),
  intervalMinutes:field('integer','Maintenance interval in minutes.',{minimum:1,maximum:10080}),
});
export const cleanupSchema={type:'object',properties:{
  archived:field('integer','Sessions archived in this bounded batch.'),deleted:field('integer','Local archived sessions permanently removed.'),
  skipped:field('integer','Protected active sessions skipped.'),hasMore:field('boolean','Another bounded maintenance batch is available.'),
},required:['archived','deleted','skipped','hasMore'],additionalProperties:false};

export function validatePolicy(input) {
  const result={...defaultPolicy,...input};
  for(const [key,value] of Object.entries(result)){
    const rule=policySchema.properties[key];
    if(!rule || (rule.type==='boolean'?typeof value!=='boolean':!Number.isInteger(value)||value<rule.minimum||value>rule.maximum))throw Error('Invalid Ask policy: '+key);
  }
  return result;
}

export class SessionLibrary {
  constructor(store,sessions,hooks,policy) {this.store=store;this.sessions=sessions;this.hooks=hooks;this.policy=validatePolicy(policy);}
  get(id){
    let session=this.sessions.get(id);
    if(!session){
      this.trim(Date.now(),15);
      if(this.sessions.size>=128)throw Error('会话缓存忙，请等待正在运行或保存的任务完成');
      session=this.store.get(id);if(!session)return;
      session.additionalDirectories ??=[];session.tools ??=[];session.kind ??='chat';session.connection='disconnected';delete session.busy;
      if(session.status==='running' || session.turn?.status==='running'){
        session.status='idle';if(session.turn)session.turn.status='interrupted';session.recoverPending=true;
      }
      this.sessions.set(id,session);
    }else{this.sessions.delete(id);this.sessions.set(id,session);}
    return session;
  }
  sync(){for(const session of this.sessions.values())this.store.update(session);}
  list(input){this.sync();const result=this.store.list(input);
    for(const summary of result.sessions){const live=this.sessions.get(summary.id);summary.connection=live?.connection ?? 'disconnected';}
    return result;
  }
  protected(session){return session.status==='running'||Boolean(session.busy)||session.connection==='connecting'||Boolean(session.turn?.interactionId)||this.hooks.hasPermission(session.id);}
  trim(now=Date.now(),limit=16){
    for(const session of this.sessions.values()){
      if(session.id===this.hooks.current()||this.protected(session)||this.store.dirtyHistories.has(session.id))continue;
      const expired=session.kind==='ask' && now-(session.updatedAt ?? session.createdAt)>60000;
      if(this.sessions.size<=limit && !expired)continue;
      this.hooks.release(session);this.store.update(session);this.sessions.delete(session.id);this.store.release(session.id);
    }
  }
  async archive(session,archived=true){
    if(session.kind!=='ask')throw Error('仅 Ask 会话使用此归档列表');
    if(this.protected(session))throw Error('运行中、待确认或正在操作的会话不能归档');
    if(Boolean(session.archivedAt)===archived)return {sessionId:session.id,archived};
    session.busy='archive';
    try{
      if(archived){this.hooks.release(session);await this.hooks.revoke(session);session.archivedAt=Date.now();this.hooks.clearCurrent(session.id);}
      else{session.archivedAt=null;session.updatedAt=Date.now();}
      await this.hooks.persist();return {sessionId:session.id,archived};
    }finally{delete session.busy;}
  }
  async cleanup(){
    if(this.maintenance)return this.maintenance;
    this.maintenance=this.runCleanup().finally(()=>{this.maintenance=null;});return this.maintenance;
  }
  async runCleanup(){
    const result={archived:0,deleted:0,skipped:0,hasMore:false};
    this.sync();const now=Date.now(),day=86400000,p=this.policy;
    const exclude=[...this.sessions.values()].filter(s=>s.id===this.hooks.current()||this.protected(s)).map(s=>s.id);
    const candidates=input=>this.store.candidates({...input,exclude});
    const archive=new Set();
    if(p.archiveAfterDays)for(const id of candidates({archived:false,before:now-p.archiveAfterDays*day,limit:51}))archive.add(id);
    if(p.maxActive)for(const id of candidates({archived:false,before:now+1,offset:p.maxActive,limit:51}))archive.add(id);
    const remove=new Set();
    if(p.deleteAfterDays)for(const id of candidates({archived:true,before:now-p.deleteAfterDays*day,limit:51}))remove.add(id);
    if(p.maxArchived){const excess=Math.max(0,this.store.counts().archived-p.maxArchived);
      for(const id of candidates({archived:true,before:now+1,limit:Math.min(excess,51)}))remove.add(id);}
    const items=[...[...remove].map(id=>[id,true]),...[...archive].map(id=>[id,false])];
    result.hasMore=items.length>50;
    for(const [id,deleting] of items.slice(0,50)){
      const session=this.get(id);
      if(!session || id===this.hooks.current() || this.protected(session)){++result.skipped;continue;}
      if(deleting){
        // Hold the same admission lock as manual deletion across asynchronous I/O.
        session.busy='cleanup';
        try{await this.hooks.remove(session);++result.deleted;}
        finally{delete session.busy;}
      }
      else{await this.archive(session);++result.archived;}
    }
    await this.hooks.persist();return result;
  }
  schedule(report,publish,delay=this.policy.intervalMinutes*60000){
    clearTimeout(this.timer);if(!this.policy.enabled || this.stopped)return;
    this.timer=setTimeout(async()=>{
      let next=this.policy.intervalMinutes*60000;
      try{const result=await this.cleanup();if(result.archived||result.deleted)publish();if(result.hasMore && (result.archived||result.deleted))next=1000;}
      catch(error){report(error);}
      finally{this.schedule(report,publish,next);}
    },delay);this.timer.unref?.();
  }
  async stop(){this.stopped=true;clearTimeout(this.timer);await this.maintenance;}
}
