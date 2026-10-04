import net from 'node:net';
import {randomUUID} from 'node:crypto';

export class HostClient {
  constructor(port, timeout = 10000) { this.port=port; this.timeout=timeout; this.pending=new Map(); }
  async connect() {
    this.socket=net.createConnection({host:'127.0.0.1',port:this.port});
    this.socket.setEncoding('utf8');
    let buffer='';
    this.socket.on('data', data => {
      buffer+=data;
      let at;
      while ((at=buffer.indexOf('\n')) >= 0) {
        const line=buffer.slice(0,at); buffer=buffer.slice(at+1);
        if (!line.trim()) continue;
        try {
          const reply=JSON.parse(line);
          // Older Overlay hosts respond in socket order without an echoed ID.
          const id=reply.requestId ?? this.pending.keys().next().value;
          const item=this.pending.get(id);
          if (item) { this.pending.delete(id); clearTimeout(item.timer); item.resolve(reply); }
        } catch (error) { this.close(error); }
      }
    });
    this.socket.on('error', error => this.close(error));
    const socket=this.socket;
    socket.on('close', () => {if(this.socket===socket)this.close(new Error('Overlay connection closed'));});
    await new Promise((resolve,reject) => {
      const timer=setTimeout(()=>{ this.close(new Error('Overlay connection timed out')); reject(new Error('Overlay connection timed out')); },this.timeout);
      this.socket.once('connect',()=>{clearTimeout(timer);resolve();});
      this.socket.once('error',error=>{clearTimeout(timer);reject(error);});
    });
  }
  request(command, args={}, allowedCommands) {
    if (!this.socket || this.socket.destroyed) return Promise.reject(new Error('Overlay is not connected'));
    return new Promise((resolve,reject) => {
      const id=randomUUID();
      const timer=setTimeout(()=>this.close(new Error(`Overlay command timed out: ${command}`)),this.timeout);
      this.pending.set(id,{resolve,reject,timer});
      this.socket.write(JSON.stringify({requestId:id,command,arguments:args,allowedCommands})+'\n',error=>{if(error)this.close(error);});
    });
  }
  close(error=new Error('Overlay connection closed')) {
    for (const item of this.pending.values()) { clearTimeout(item.timer); item.reject(error); }
    this.pending.clear(); this.socket?.destroy();
  }
}
