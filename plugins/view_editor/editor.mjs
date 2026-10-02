import {corners,dragMatrix} from './geometry.mjs';
const $=id=>document.getElementById(id),call=(name,args={})=>window.overlay.host.call(name,args);
let state,drag,preview,busy=false,closed=false,revision=0;
const handles=['nw','ne','se','sw','n','e','s','w'];
for(const h of handles){const el=document.createElement('div');el.className='handle '+(h.length===1?'edge':'');el.dataset.handle=h;el.dataset.ovlInput='capture';el.style.cursor=h+'-resize';$('handles').append(el);}
function render() {
  $('preview').style.display=$('handles').style.display=state?'':'none';
  $('toolbar').hidden=!state||state.quick;
  if(!state)return;
  const g=state.geometry,m=drag?.matrix||preview||g.matrix,p=corners(g,m);
  $('mask').setAttribute('points',p.map(p=>p.join(',')).join(' '));
  [...$('handles').children].forEach((el,i)=>{
    const a=p[i%4],b=p[(i+1)%4];
    el.style.left=a[0]+'px';el.style.top=a[1]+'px';
    if(i>=4){el.style.width=Math.hypot(b[0]-a[0],b[1]-a[1])+'px';el.style.transform=`rotate(${Math.atan2(b[1]-a[1],b[0]-a[0])}rad)`;}
  });
  const toolbar=$('toolbar');
  const left=Math.min(...p.map(p=>p[0])),top=Math.min(...p.map(p=>p[1]));
  toolbar.style.left=Math.max(8,Math.min(innerWidth-toolbar.offsetWidth-8,left))+'px';
  toolbar.style.top=Math.max(8,Math.min(innerHeight-toolbar.offsetHeight-8,top-toolbar.offsetHeight-12))+'px';
  $('size').textContent=`${Math.round(Math.hypot(...m.slice(0,3)))} × ${Math.round(Math.hypot(...m.slice(4,7)))}`;
  $('opacity').value=Math.round(state.opacity*100);$('opacityValue').value=Math.round(state.opacity*100)+'%';
  $('opacity').disabled=!state.canSetOpacity;
  $('zoomValue').value=Math.round(100*1.2**state.zoomLevel)+'%';
}
function error(e){$('error').textContent=String(e.message||e);$('toolbar').hidden=false;}
async function apply(args) {
  if(busy||closed||!state)return;
  busy=true;$('error').textContent='';
  try{state=await call('view-editor.apply',{view:state.target,...args});}
  catch(e){
    error(e);
    try{state=await call('view-editor.snapshot');}
    catch(refreshError){error(refreshError);}
  }
  finally{busy=false;preview=null;render();}
}
document.addEventListener('pointerdown',e=>{
  const el=e.target.closest('[data-handle]');if(!el||!state||busy||e.button!==0)return;
  e.preventDefault();el.setPointerCapture(e.pointerId);
  drag={element:el,id:e.pointerId,view:state.target,start:[e.clientX,e.clientY],geometry:state.geometry,handle:el.dataset.handle,matrix:[...state.geometry.matrix],moved:false};
  void call('view-editor.drag',{view:state.target,active:true}).catch(err=>{finish(e,true);error(err);});
});
document.addEventListener('pointermove',e=>{
  if(!drag||drag.id!==e.pointerId)return;
  try{drag.matrix=dragMatrix(drag.geometry,drag.start,[e.clientX,e.clientY],drag.handle);drag.moved ||= Math.hypot(e.clientX-drag.start[0],e.clientY-drag.start[1])>1;render();}
  catch(e){error(e);}
});
async function finish(e,cancel=false) {
  if(!drag||drag.id!==e.pointerId)return;
  const done=drag;drag=null;
  if(done.element.hasPointerCapture(e.pointerId))done.element.releasePointerCapture(e.pointerId);
  if(done.moved&&!cancel){preview=done.matrix;await apply({matrix:done.matrix,expected:done.geometry.matrix});}else render();
  try{await call('view-editor.drag',{view:done.view,active:false});}catch(err){if(!closed)error(err);}
}
document.addEventListener('pointerup',e=>finish(e));
document.addEventListener('pointercancel',e=>finish(e,true));
document.addEventListener('lostpointercapture',e=>finish(e,true));
$('opacity').addEventListener('input',()=>{$('opacityValue').value=$('opacity').value+'%';});
$('opacity').addEventListener('change',()=>void apply({opacity:Number($('opacity').value)/100}));
$('zoomOut').onclick=()=>void apply({zoomLevel:Math.max(-10,state.zoomLevel-1)});
$('zoomIn').onclick=()=>void apply({zoomLevel:Math.min(10,state.zoomLevel+1)});
$('zoomReset').onclick=()=>void apply({zoomLevel:0});
$('close').onclick=async()=>{closed=true;try{await call('view-editor.close');}catch(e){closed=false;error(e);}};
async function refresh(){
  if(closed)return;
  const start=revision;
  if(!drag&&!busy&&document.activeElement!==$('opacity'))try{const next=await call('view-editor.snapshot');if(!drag&&!busy&&start===revision){state=next;render();}}catch(e){error(e);}
  if(!closed)setTimeout(refresh,500);
}
window.overlayHostBridge?.subscribe(event=>{
  if(event.method!=='view-editor.update'||drag||busy)return;
  ++revision;state=event.payload.state;render();
});
render();
void call('view-editor.ready').then(next=>{if(!revision){state=next;render();}}).catch(error).finally(refresh);
