export const identity = () => [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1];
export function multiply(a,b) {
  const r=Array(16).fill(0);
  for(let c=0;c<4;c++)for(let row=0;row<4;row++)for(let k=0;k<4;k++)r[c*4+row]+=a[k*4+row]*b[c*4+k];
  return r;
}
export function inverse(m) {
  const a=Array.from({length:4},(_,r)=>[...Array.from({length:4},(_,c)=>m[c*4+r]),...Array.from({length:4},(_,c)=>+(r===c))]);
  for(let c=0;c<4;c++) {
    let p=c;for(let r=c+1;r<4;r++)if(Math.abs(a[r][c])>Math.abs(a[p][c]))p=r;
    if(Math.abs(a[p][c])<1e-10)throw Error('View 变换不可逆');
    [a[c],a[p]]=[a[p],a[c]];const n=a[c][c];a[c]=a[c].map(v=>v/n);
    for(let r=0;r<4;r++)if(r!==c){const n=a[r][c];a[r]=a[r].map((v,k)=>v-n*a[c][k]);}
  }
  return Array.from({length:16},(_,i)=>a[i%4][4+Math.floor(i/4)]);
}
const point=(m,x,y,z)=>Array.from({length:4},(_,r)=>m[r]*x+m[4+r]*y+m[8+r]*z+m[12+r]);
export function geometry(scene,id) {
  const view=scene.views.find(v=>v.id===id), node=scene.nodes.find(n=>n.id===view?.node);
  const output=scene.outputs.find(o=>o.id===view?.output), camera=scene.cameras.find(c=>c.id===output?.camera);
  if(!view||!node||!output||!camera)throw Error('View 或输出已不存在');
  const nodes=new Map(scene.nodes.map(n=>[n.id,n]));
  const world=id=>{const n=nodes.get(id);if(!n)return identity();return multiply(world(n.parent),n.matrix);};
  const parentProjection=multiply(multiply(camera.projectionMatrix,inverse(world(camera.node))),world(node.parent));
  return {matrix:node.matrix,output,camera,parentProjection};
}
export function corners(g,m=g.matrix) {
  const projection=multiply(g.parentProjection,m);
  return [[-.5,.5],[.5,.5],[.5,-.5],[-.5,-.5]].map(([x,y])=>{
    const p=point(projection,x,y,0);
    if(p[3]<=1e-8)throw Error('View 在相机后方');
    return [(p[0]/p[3]+1)*g.output.width/2,(1-p[1]/p[3])*g.output.height/2];
  });
}
function localPoint(g,x,y) {
  const inv=inverse(multiply(g.parentProjection,g.matrix));
  const unproject=z=>{const p=point(inv,2*x/g.output.width-1,1-2*y/g.output.height,z);return p.slice(0,3).map(v=>v/p[3]);};
  const a=unproject(0),b=unproject(1),dz=b[2]-a[2];
  if(Math.abs(dz)<1e-10)throw Error('View 与屏幕方向平行');
  const t=-a[2]/dz;return [a[0]+t*(b[0]-a[0]),a[1]+t*(b[1]-a[1])];
}
export function dragMatrix(g,start,end,handle) {
  const a=localPoint(g,...start),b=localPoint(g,...end), dx=b[0]-a[0],dy=b[1]-a[1];
  const m=[...g.matrix];let cx=dx,cy=dy,sx=1,sy=1;
  if(handle!=='move') {
    let l=-.5,r=.5,t=.5,bottom=-.5;
    const width=Math.hypot(...m.slice(0,3)),height=Math.hypot(...m.slice(4,7));
    const clamp=(v,min,max)=>Math.max(min,Math.min(max,v));
    if(handle.includes('w'))l=clamp(l+dx,r-8192/width,r-24/width);
    if(handle.includes('e'))r=clamp(r+dx,l+24/width,l+8192/width);
    if(handle.includes('n'))t=clamp(t+dy,bottom+24/height,bottom+8192/height);
    if(handle.includes('s'))bottom=clamp(bottom+dy,t-8192/height,t-24/height);
    sx=r-l;sy=t-bottom;cx=(l+r)/2;cy=(t+bottom)/2;
  }
  for(let i=0;i<3;i++){m[12+i]+=m[i]*cx+m[4+i]*cy;m[i]*=sx;m[4+i]*=sy;}
  return m;
}
