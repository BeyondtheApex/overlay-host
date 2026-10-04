import {readFile,writeFile,appendFile,rename,mkdir,unlink,truncate} from 'node:fs/promises';
import {createHash,randomUUID} from 'node:crypto';
import {join} from 'node:path';

// Metadata is small and atomic. Histories append changed text, never rewrite old turns.
export class SessionStore {
  constructor(directory) { this.directory=directory;this.queue=Promise.resolve();this.saved=new Map(); }
  path(id){return join(this.directory,createHash('sha256').update(id).digest('hex')+'.jsonl');}
  async load() {
    await mkdir(this.directory,{recursive:true});
    let state;
    try {state=JSON.parse(await readFile(join(this.directory,'sessions.json'),'utf8'));}
    catch(error){if(error.code==='ENOENT')return {sessions:[],current:null};throw error;}
    for(const session of state.sessions){
      let content='';try{content=await readFile(this.path(session.id),'utf8');}catch(error){if(error.code!=='ENOENT')throw error;}
      // Only a trailing incomplete record can result from interrupted appendFile.
      if(content && !content.endsWith('\n')){content=content.slice(0,content.lastIndexOf('\n')+1);await truncate(this.path(session.id),Buffer.byteLength(content));}
      const records=new Map((session.messages ?? []).map(message=>{message.id ??= randomUUID();return [message.id,message];}));
      for(const line of content.split('\n'))if(line){
        const {message,offset,text,outputOffset,outputText}=JSON.parse(line);
        const previous=records.get(message.id);
        if(offset && (!previous || previous.content.length!==offset))throw new Error('ACP history offset mismatch');
        if(outputOffset && (!previous || previous.output?.length!==outputOffset))throw new Error('ACP output offset mismatch');
        records.set(message.id,{...message,content:(offset?previous.content:'')+text,...(outputText!==undefined?{output:(outputOffset?previous.output:'')+outputText}:{})});
      }
      session.messages=[...records.values()];
      this.saved.set(session.id,new Map(content?session.messages.map(message=>[message.id,{content:message.content,output:message.output,revision:message.revision}]):[]));
    }
    return state;
  }
  remove(id) {
    const result=this.queue.then(async()=>{await unlink(this.path(id)).catch(error=>{if(error.code!=='ENOENT')throw error;});this.saved.delete(id);});
    this.queue=result.catch(()=>{});return result;
  }
  save(sessions,current) {
    const result=this.queue.then(async()=>{
      for(const session of sessions.values()){
        const saved=this.saved.get(session.id) ?? new Map();const records=[],updates=[];
        for(const message of session.messages){
          const previous=saved.get(message.id);
          // Revision changes capture status/metadata-only updates. Immutable
          // older messages need no JSON serialization during a stream flush.
          if(previous?.content===message.content && previous.revision===message.revision)continue;
          const {content,output,...metadata}=message;
          const offset=previous && message.content.startsWith(previous.content)?previous.content.length:0;
          const outputOffset=typeof output==='string' && previous?.output && output.startsWith(previous.output)?previous.output.length:0;
          records.push(JSON.stringify({message:metadata,offset,text:content.slice(offset),...(output!==undefined?{outputOffset,outputText:output.slice(outputOffset)}:{})}));updates.push({id:message.id,content,output,revision:message.revision});
        }
        if(records.length)await appendFile(this.path(session.id),records.join('\n')+'\n');
        for(const message of updates)saved.set(message.id,message);
        this.saved.set(session.id,saved);
      }
      const metadata={current,sessions:[...sessions.values()].map(({messages,busy,connection,...session})=>session)};
      const path=join(this.directory,'sessions.json');
      await writeFile(path+'.tmp',JSON.stringify(metadata));await rename(path+'.tmp',path);
    });
    this.queue=result.catch(()=>{});return result;
  }
}
