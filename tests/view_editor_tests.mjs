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
const commands=new Map(),bindings=[],writes=[];
const inventory={pages:[{id:8},{id:10}],views:[{id:3,page:8,canTransform:true,canSetOpacity:true,bound:true}]};
await activate({commands:{register:(name,_,fn)=>commands.set(name,fn)},host:{call:async(name,args)=>{
 if(name==='overlay.hotkey.default.register'){bindings.push(args);return {};}
 if(name==='overlay.scene.query')return scene;
 if(name==='overlay.runtime.inventory')return inventory;
 if(name==='overlay.focus.get')return {view:3};
 if(name==='overlay.page.create')return {page:10,view:11};
 if(name==='overlay.page.scene')return {node:12};
 if(name==='overlay.page.status')return {zoomLevel:0};
 if(name==='overlay.view.transform'){writes.push(args);scene.nodes[1].matrix=args.matrix;}
 return {};
}}});
assert.equal(bindings[0].context,'focus');assert.equal(bindings[0].key,82);assert.equal(bindings[0].modifiers,3);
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
