import {initDropdowns} from './dropdown.js';
initDropdowns();
export {refreshDropdowns} from './dropdown.js';
export const $ = id => document.getElementById(id);
let messageTimer;
export async function call(name,args={}) {
  if(!window.overlayHostBridge) throw Error('宿主连接尚未就绪');
  return window.overlayHostBridge.request(name,args);
}
export function message(text,error=false) {
  clearTimeout(messageTimer);
  const node=$('message');if(node.textContent!==text)node.textContent=text;if(node.classList.contains('error')!==error)node.classList.toggle('error',error);if(node.hidden!==!text)node.hidden=!text;
  if(text&&!error)messageTimer=setTimeout(()=>message(''),3000);
}
export function action(id,fn) {
  $(id).addEventListener('click',async()=>{
    $(id).disabled=true;
    try {await fn();}catch(e){message(e.message,true);}finally{$(id).disabled=false;}
  });
}
export const phases={idle:'准备就绪',loading:'加载模型',running:'正在聆听',stopping:'完成剩余识别',stopped:'已停止',error:'通道异常'};
export function time(ms) {
  const s=Math.max(0,Math.floor(ms/1000));
  return [Math.floor(s/3600),Math.floor(s/60)%60,s%60].map(n=>String(n).padStart(2,'0')).join(':');
}
