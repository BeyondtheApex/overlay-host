import {spawn} from 'node:child_process';
import {createInterface} from 'node:readline';
import {clientCapabilities} from './protocol.mjs';

export class AcpConnection {
  constructor(config, onUpdate, onRequest, onClose=()=>{}) {
    this.config=config; this.onUpdate=onUpdate; this.onRequest=onRequest; this.onClose=onClose;
    this.pending=new Map(); this.nextId=1; this.closed=false;
  }
  write(value) {
    if(this.closed || !this.child?.stdin.writable) throw new Error('ACP connection is closed');
    this.child.stdin.write(JSON.stringify({jsonrpc:'2.0',...value})+'\n',error=>{if(error)this.close(error);});
  }
  notify(method,params) { this.write({method,params}); }
  request(method,params,timeout=this.config.requestTimeoutMs ?? 30000) {
    if(this.closed)return Promise.reject(new Error('ACP connection is closed'));
    return new Promise((resolve,reject)=>{
      const id=this.nextId++;
      const timer=setTimeout(()=>this.close(new Error(`ACP request timed out: ${method}`)),timeout);
      this.pending.set(id,{resolve,reject,timer});
      try { this.write({id,method,params}); } catch(error) { this.close(error); }
    });
  }
  async start() {
    this.child=spawn(this.config.command,this.config.args ?? [],{cwd:this.config.cwd || process.cwd(),env:{...process.env,...this.config.env},windowsHide:true,stdio:['pipe','pipe','pipe']});
    this.child.on('error',error=>this.close(error));
    this.child.stdin.on('error',error=>this.close(error));
    this.child.on('exit',(code,signal)=>this.close(new Error(`Agent exited (${signal || code})`)));
    // readline's decoder preserves UTF-8 characters split across pipe reads.
    this.lines=createInterface({input:this.child.stdout,crlfDelay:Infinity});
    this.lines.on('line',line=>{try { this.message(JSON.parse(line)); } catch(error) { this.close(new Error(`Invalid ACP message: ${error.message}`)); }});
    this.child.stderr.setEncoding('utf8');
    this.child.stderr.on('data',text=>this.onUpdate({method:'agent/log',params:{text}}));
    this.initialized=await this.request('initialize',{protocolVersion:1,clientInfo:{name:'overlay-acp',version:'0.3.0'},clientCapabilities});
    if(this.initialized?.protocolVersion!==1) { this.close(new Error('Unsupported ACP protocol version')); throw new Error('Unsupported ACP protocol version'); }
    return this.initialized;
  }
  message(message) {
    if(message.jsonrpc!=='2.0') throw new Error('expected JSON-RPC 2.0');
    if(typeof message.method==='string') {
      if(message.id===undefined) return this.onUpdate(message);
      let answered=false;
      const reply=(result,error)=>{
        if(answered || this.closed) return;
        answered=true; this.write({id:message.id,...(error?{error}:{result})});
      };
      if(message.method!=='session/request_permission') return reply(null,{code:-32601,message:'Client method not supported'});
      return this.onRequest({id:message.id,params:message.params ?? {},reply});
    }
    const item=this.pending.get(message.id);
    if(!item) return;
    this.pending.delete(message.id); clearTimeout(item.timer);
    if(message.error) { const error=new Error(message.error.message || 'ACP request failed'); error.code=message.error.code; item.reject(error); }
    else item.resolve(message.result);
  }
  close(error=new Error('ACP connection closed')) {
    if(this.closed) return;
    this.closed=true;
    for(const item of this.pending.values()) { clearTimeout(item.timer); item.reject(error); }
    this.pending.clear(); this.lines?.close(); this.child?.kill(); this.onClose(error);
  }
}
