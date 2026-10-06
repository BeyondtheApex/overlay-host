// Link the already-built native package into the running host's global catalog.
import {resolve} from 'node:path';
import {access} from 'node:fs/promises';
import {HostClient} from '../../mcp_gateway/host-client.mjs';
const source=resolve(import.meta.dirname,'../build/package');
await access(resolve(source,'native/live_captions.dll'));
const host=new HostClient(43127,30000);
try{
  await host.connect();
  const result=await host.request('overlay.package.link',{source,id:'live-captions',version:'1.0.0',kind:'native',enable:true,scope:'global'});
  if(result.code)throw Error(result.error);
  const settings=await host.request('overlay.plugin.settings.open',{id:'live-captions'});
  if(settings.code)throw Error(settings.error);
  console.log('实时字幕已安装并打开配置 Overlay。');
}finally{host.close();}
