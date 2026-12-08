import {readFile,appendFile,mkdir,unlink} from 'node:fs/promises';
import {readFileSync,truncateSync} from 'node:fs';
import {createHash} from 'node:crypto';
import {DatabaseSync} from 'node:sqlite';
import {join} from 'node:path';

// Indexed summaries and lazy histories: a list never opens history files.
export class SessionStore {
  constructor(directory) { this.directory=directory;this.queue=Promise.resolve();this.saved=new Map();this.loaded=new Set();this.dirtyHistories=new Set();this.historyVersions=new Map();this.revision=0; }
  path(id){return join(this.directory,createHash('sha256').update(id).digest('hex')+'.jsonl');}
  async load({lazy=false}={}) {
    await mkdir(this.directory,{recursive:true});
    this.db=new DatabaseSync(join(this.directory,'sessions.sqlite'));
    this.db.exec(`PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA busy_timeout=5000;
      CREATE TABLE IF NOT EXISTS sessions(id TEXT PRIMARY KEY,kind TEXT NOT NULL,archived INTEGER NOT NULL,
        archived_at INTEGER NOT NULL,updated_at INTEGER NOT NULL,agent_key TEXT,agent_session TEXT,interrupted INTEGER NOT NULL,metadata TEXT NOT NULL);
      CREATE INDEX IF NOT EXISTS sessions_listing ON sessions(kind,archived,updated_at DESC,id DESC);
      CREATE INDEX IF NOT EXISTS sessions_archive ON sessions(kind,archived,archived_at,id);
      CREATE INDEX IF NOT EXISTS sessions_remote ON sessions(agent_key,agent_session);
      CREATE INDEX IF NOT EXISTS sessions_interrupted ON sessions(interrupted,id);
      CREATE TABLE IF NOT EXISTS state(key TEXT PRIMARY KEY,value TEXT);`);
    if(!this.db.prepare("SELECT value FROM state WHERE key='version'").get()) {
      let legacy={sessions:[],current:null};
      try {legacy=JSON.parse(await readFile(join(this.directory,'sessions.json'),'utf8'));}
      catch(error){if(error.code!=='ENOENT')throw error;}
      this.db.exec('BEGIN IMMEDIATE');
      try {
        for(const value of legacy.sessions) {
          const session={...value,kind:value.kind ?? (value.workflow && value.id!==legacy.current?'ask':'chat')};
          session.recoverPending=['running','interrupted'].includes(session.turn?.status);
          if(session.messages){
            session.legacyMessages=session.messages;session.messages=this.readHistory(session);
            delete session.legacyMessages;await this.save(new Map([[session.id,session]]),null);this.release(session.id);
          }else this.update(session);
        }
        this.db.prepare('INSERT OR REPLACE INTO state VALUES (?,?)').run('current',JSON.stringify(legacy.current));
        this.db.prepare('INSERT INTO state VALUES (?,?)').run('version','1');
        this.db.exec('COMMIT');
      }catch(error){this.db.exec('ROLLBACK');throw error;}
      // Histories remain in place; the committed index replaces JSON metadata.
      await unlink(join(this.directory,'sessions.json')).catch(error=>{if(error.code!=='ENOENT')throw error;});
    }
    const current=JSON.parse(this.db.prepare("SELECT value FROM state WHERE key='current'").get()?.value ?? 'null');
    return {current,sessions:lazy?[]:this.db.prepare('SELECT id FROM sessions ORDER BY updated_at,id').all().map(({id})=>{
      const session=this.get(id);session.messages;return session;
    })};
  }
  has(id){return Boolean(id && this.db.prepare('SELECT 1 FROM sessions WHERE id=?').get(id));}
  get(id) {
    if(!id)return undefined;
    const row=this.db.prepare('SELECT metadata FROM sessions WHERE id=?').get(id);if(!row)return undefined;
    const session=JSON.parse(row.metadata);let messages;
    Object.defineProperty(session,'messages',{configurable:true,enumerable:false,
      get:()=>{if(!messages){messages=this.readHistory(session);this.loaded.add(id);}return messages;},
      set:value=>{messages=value;this.loaded.add(id);this.touch(id);}});
    return session;
  }
  readHistory(session) {
    let content='';try{content=readFileSync(this.path(session.id),'utf8');}catch(error){if(error.code!=='ENOENT')throw error;}
    if(content && !content.endsWith('\n')){content=content.slice(0,content.lastIndexOf('\n')+1);truncateSync(this.path(session.id),Buffer.byteLength(content));}
    const records=new Map((session.legacyMessages ?? []).map((message,index)=>{message.id ??= 'legacy-'+createHash('sha256').update(session.id+':'+index).digest('hex');return [message.id,message];}));
    for(const line of content.split('\n'))if(line){
      const {message,offset,text,outputOffset,outputText}=JSON.parse(line),previous=records.get(message.id);
      if(offset && (!previous || previous.content.length!==offset))throw new Error('ACP history offset mismatch');
      if(outputOffset && (!previous || previous.output?.length!==outputOffset))throw new Error('ACP output offset mismatch');
      records.set(message.id,{...message,content:(offset?previous.content:'')+text,...(outputText!==undefined?{output:(outputOffset?previous.output:'')+outputText}:{})});
    }
    const messages=[...records.values()];session.messageCount=messages.length;
    this.saved.set(session.id,new Map(content && !session.legacyMessages?messages.map(message=>[message.id,{content:message.content,output:message.output,revision:message.revision}]):[]));
    return messages;
  }
  update(session) {
    const {busy,connection,...metadata}=Object.fromEntries(Object.entries(session).filter(([key])=>key!=='messages'));
    metadata.kind ??= 'chat';metadata.archivedAt ??= null;
    metadata.updatedAt ??= metadata.turn?.finishedAt ?? metadata.createdAt ?? Date.now();
    const existing=this.db.prepare('SELECT kind,archived,metadata FROM sessions WHERE id=?').get(session.id);
    const serialized=JSON.stringify(metadata);if(existing?.metadata===serialized)return;
    this.db.prepare(`INSERT INTO sessions VALUES (?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET
      kind=excluded.kind,archived=excluded.archived,archived_at=excluded.archived_at,updated_at=excluded.updated_at,
      agent_key=excluded.agent_key,agent_session=excluded.agent_session,interrupted=excluded.interrupted,metadata=excluded.metadata`)
      .run(session.id,metadata.kind,Number(Boolean(metadata.archivedAt)),metadata.archivedAt ?? 0,metadata.updatedAt,
        metadata.agentKey ?? null,metadata.agentSessionId ?? null,Number(metadata.status==='running'||Boolean(metadata.recoverPending)),serialized);
    if(!existing || existing.kind!==metadata.kind || existing.archived!==Number(Boolean(metadata.archivedAt)))this.countCache=null;
    ++this.revision;
  }
  counts(){
    if(!this.countCache){this.countCache={chat:0,ask:0,archived:0};
      for(const row of this.db.prepare('SELECT kind,archived,count(*) AS total FROM sessions GROUP BY kind,archived').all())
        this.countCache[row.archived?'archived':row.kind]+=row.total;
    }
    return {...this.countCache};
  }
  list({kind='chat',archived=false,limit=50,cursor}={}) {
    if(!['chat','ask'].includes(kind)||typeof archived!=='boolean'||!Number.isInteger(limit)||limit<1||limit>100)throw Error('Invalid session list filter');
    const params=[kind,Number(archived)];let after='';
    if(cursor){let key;try{key=JSON.parse(Buffer.from(cursor,'base64url').toString());}catch{throw Error('Invalid session cursor');}
      if(key.kind!==kind||key.archived!==archived||!Number.isSafeInteger(key.at)||typeof key.id!=='string')throw Error('Invalid session cursor');
      after=' AND (updated_at,id)<(?,?)';params.push(key.at,key.id);
    }
    const rows=this.db.prepare(`SELECT id,updated_at,metadata FROM sessions WHERE kind=? AND archived=?${after} ORDER BY updated_at DESC,id DESC LIMIT ?`).all(...params,limit+1);
    const more=rows.length>limit;if(more)rows.pop();const last=rows.at(-1);
    const sessions=rows.map(row=>{const s=JSON.parse(row.metadata);return {
      id:s.id,kind:s.kind,title:s.title,createdAt:s.createdAt,updatedAt:s.updatedAt,archivedAt:s.archivedAt ?? null,
      cwd:s.cwd,additionalDirectories:s.additionalDirectories ?? [],tools:s.tools ?? [],status:s.status ?? 'idle',
      turn:s.turn ?? null,messageCount:s.messageCount ?? null,
    };});
    return {sessions,kind,archived,limit,nextCursor:more?Buffer.from(JSON.stringify({kind,archived,at:last.updated_at,id:last.id})).toString('base64url'):null,counts:this.counts(),revision:this.revision};
  }
  findRemote(key,id){return this.db.prepare('SELECT id FROM sessions WHERE agent_key=? AND agent_session=? LIMIT 1').get(key,id)?.id;}
  interrupted(cursor=''){return this.db.prepare('SELECT id FROM sessions WHERE interrupted=1 AND id>? ORDER BY id LIMIT 16').all(cursor);}
  candidates({archived,before,offset=0,limit=50,exclude=[]}) {
    const excluded=exclude.length?` AND id NOT IN (${exclude.map(()=>'?').join(',')})`:'';
    return this.db.prepare(`SELECT id FROM sessions WHERE kind='ask' AND archived=? AND ${archived?'archived_at':'updated_at'}<?
      AND COALESCE(json_extract(metadata,'$.status'),'idle')<>'running' AND json_extract(metadata,'$.turn.interactionId') IS NULL${excluded}
      ORDER BY ${archived?'archived_at ASC':'updated_at DESC'},id LIMIT ? OFFSET ?`).all(Number(archived),before,...exclude,limit,offset).map(row=>row.id);
  }
  touch(id){this.dirtyHistories.add(id);this.historyVersions.set(id,(this.historyVersions.get(id) ?? 0)+1);}
  release(id){this.saved.delete(id);this.loaded.delete(id);this.dirtyHistories.delete(id);this.historyVersions.delete(id);}
  remove(id) {
    const result=this.queue.then(async()=>{
      await unlink(this.path(id)).catch(error=>{if(error.code!=='ENOENT')throw error;});
      this.db.prepare('DELETE FROM sessions WHERE id=?').run(id);this.countCache=null;++this.revision;this.release(id);
    });this.queue=result.catch(()=>{});return result;
  }
  save(sessions,current) {
    const result=this.queue.then(async()=>{
      // LRU reads can reorder the live Map while a history append yields.
      for(const session of [...sessions.values()]){
        if(this.loaded.has(session.id) || Array.isArray(Object.getOwnPropertyDescriptor(session,'messages')?.value)) {
          const version=this.historyVersions.get(session.id);
          const saved=this.saved.get(session.id) ?? new Map(),records=[],updates=[];
          for(const message of session.messages){
            const previous=saved.get(message.id);
            if(previous?.content===message.content && previous.revision===message.revision)continue;
            const {content,output,...metadata}=message;
            const offset=previous && content.startsWith(previous.content)?previous.content.length:0;
            const outputOffset=typeof output==='string' && previous?.output && output.startsWith(previous.output)?previous.output.length:0;
            records.push(JSON.stringify({message:metadata,offset,text:content.slice(offset),...(output!==undefined?{outputOffset,outputText:output.slice(outputOffset)}:{})}));
            updates.push({id:message.id,content,output,revision:message.revision});
          }
          if(records.length)await appendFile(this.path(session.id),records.join('\n')+'\n');
          for(const message of updates)saved.set(message.id,message);
          this.saved.set(session.id,saved);session.messageCount=session.messages.length;delete session.legacyMessages;
          if(this.historyVersions.get(session.id)===version)this.dirtyHistories.delete(session.id);
        }
        this.update(session);
      }
      this.db.prepare('INSERT OR REPLACE INTO state VALUES (?,?)').run('current',JSON.stringify(current));
    });this.queue=result.catch(()=>{});return result;
  }
  async close(){await this.queue;this.db?.close();this.db=null;this.saved.clear();this.loaded.clear();}
}
