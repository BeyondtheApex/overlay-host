import assert from 'node:assert/strict';
import {identity,multiply,inverse,geometry,corners,dragMatrix} from '../plugins/view_editor/geometry.mjs';
import {activate} from '../plugins/view_editor/plugin.mjs';
const m=identity();m[0]=600;m[5]=350;m[12]=20;m[13]=30;m[14]=100;
const scene={nodes:[{id:1,parent:0,matrix:identity()},{id:2,parent:1,matrix:m}],views:[{id:3,node:2,output:4,opacity:1}],outputs:[{id:4,camera:5,width:1920,height:1080}],cameras:[{id:5,node:1,projection:'orthographic',orthographicHeight:1080,aspectRatio:1920/1080,projectionMatrix:[2/1920,0,0,0,0,2/1080,0,0,0,0,.001,0,0,0,0,1]}]};
const g=geometry(scene,3),p=corners(g),moved=dragMatrix(g,[100,100],[145,125],'move');
assert(Math.abs(moved[12]-65)<1e-6);assert(Math.abs(moved[13]-5)<1e-6);assert.equal(moved[14],100);
for(const handle of ['n','e','s','w','nw','ne','sw','se']) {
 const resized=dragMatrix(g,p[2],[p[2][0]+50,p[2][1]+30],handle);
 assert(resized.every(Number.isFinite));assert.deepEqual(g.matrix,m,'preview must not mutate source');
}
const resized=dragMatrix(g,p[2],[p[2][0]+50,p[2][1]+30],'se');
assert(Math.abs(resized[0]-650)<1e-6);assert(Math.abs(resized[5]-380)<1e-6);
assert(corners(g,resized)[0].every((v,i)=>Math.abs(v-p[0][i])<1e-6),'opposite corner stays anchored');
const rotated=[Math.cos(.2)*600,0,-Math.sin(.2)*600,0,0,350,0,0,Math.sin(.2),0,Math.cos(.2),0,20,30,100,1];
const rotatedG={...g,matrix:rotated};const transformed=dragMatrix(rotatedG,[100,100],[130,140],'move');
assert.deepEqual(transformed.slice(0,12),rotated.slice(0,12),'drag preserves all 3D basis columns');
assert(multiply(rotated,inverse(rotated)).every((v,i)=>Math.abs(v-identity()[i])<1e-6));
const commands=new Map(),bindings=[],writes=[],metadata=new Map();
let pointer={view:0,leftDown:false},creates=0;
const inventory={pages:[{id:8},{id:10}],views:[{id:3,page:8,canTransform:true,canSetOpacity:true,bound:true}]};
await activate({commands:{register:(name,_,fn,meta)=>{commands.set(name,fn);metadata.set(name,meta);}},host:{call:async(name,args)=>{
 if(name==='overlay.hotkey.default.register'){bindings.push(args);return {};}
 if(name==='overlay.scene.query')return scene;
 if(name==='overlay.runtime.inventory')return inventory;
 if(name==='overlay.focus.get')return {view:3};
 if(name==='overlay.input.pointer'){assert(!args.exclude.includes(3),'never exclude the target');return pointer;}
 if(name==='overlay.page.create'){creates++;if(!inventory.pages.some(p=>p.id===10))inventory.pages.push({id:10});return {page:10,view:11};}
 if(name==='overlay.page.scene')return {node:12};
 if(name==='overlay.page.status')return {zoomLevel:0};
 if(name==='overlay.view.transform'){writes.push(args);scene.nodes[1].matrix=args.matrix;}
 return {};
}}});
assert.equal(bindings[0].context,'focus');assert.equal(bindings[0].key,82);assert.equal(bindings[0].modifiers,3);
for (const [name, options] of metadata) {
 assert(options?.inputSchema && Object.keys(options.inputSchema).length, `${name} must declare its own input schema`);
}
assert.equal(commands.get('view-editor.open')({}),true);
await new Promise(r=>setTimeout(r,5));
await commands.get('view-editor.apply')({view:3,expected:m,matrix:moved});
assert.equal(writes.length,1);assert.equal((await commands.get('view-editor.status')()).target,3);
await assert.rejects(commands.get('view-editor.apply')({view:3,expected:m,matrix:resized}));
assert.equal(writes.length,1);
// Native window closure removes the editor Page independently of the plugin.
inventory.pages=inventory.pages.filter(item=>item.id!==10);
assert.equal((await commands.get('view-editor.status')()).page,0);
await commands.get('view-editor.close')();
assert.equal((await commands.get('view-editor.status')()).page,0);
console.log('PASS 2D projection, all resize handles, 3D basis preservation, one commit, stale edits, plugin default and lifecycle');
const quick=bindings.find(b=>b.id==='view-editor.quick');
assert.equal(metadata.get('view-editor.active').argumentType,'boolean');
assert.deepEqual([quick.key,quick.modifiers,quick.mode,quick.context,quick.command,quick.down,quick.up],
 [17,0,'hold','global','view-editor.active',true,false]);
const waitFor=async predicate=>{for(let i=0;i<40;i++){if(await predicate())return;await new Promise(r=>setTimeout(r,10));}assert.fail('quick editor timed out');};
const status=()=>commands.get('view-editor.status')();
pointer={view:3,leftDown:false};
commands.get('view-editor.active')(true);
await waitFor(async()=>(await status()).target===3);
assert.equal((await commands.get('view-editor.snapshot')()).quick,true);
const created=creates;
const edge=corners((await commands.get('view-editor.snapshot')()).geometry)[2];
pointer={view:0,leftDown:false,output:4,x:edge[0]+4,y:edge[1]+4};
await new Promise(r=>setTimeout(r,80));
assert.equal((await status()).target,3,'outside half of resize handle remains reachable');
commands.get('view-editor.active')(true);
await commands.get('view-editor.drag')({view:3,active:true});
pointer={view:0,leftDown:false};
await new Promise(r=>setTimeout(r,80));
assert.equal((await status()).target,3,'drag lock survives leaving target and physical release');
await commands.get('view-editor.drag')({view:3,active:false});
await waitFor(async()=>(await status()).target===0);
assert.equal((await status()).page,10,'reuse mask Page between hover targets');
pointer={view:3,leftDown:false};
await waitFor(async()=>(await status()).target===3);
assert.equal(creates,created);
pointer={view:999,leftDown:false};
await waitFor(async()=>(await status()).target===0);
commands.get('view-editor.active')(false);
assert.equal((await status()).page,0);
assert.equal((await status()).active,false);
commands.get('view-editor.active')(true);
commands.get('view-editor.active')(false);
await new Promise(r=>setTimeout(r,80));
assert.equal((await status()).page,0,'rapid Ctrl release must not reopen the mask');
assert.equal(writes.length,1,'hover and cancellation never write the target');
console.log('PASS bool Ctrl hold, direct hover, drag lock, mask reuse, unsupported target and rapid release');
