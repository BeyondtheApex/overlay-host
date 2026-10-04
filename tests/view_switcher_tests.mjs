import assert from 'node:assert/strict';
import {activate} from '../plugins/view_switcher/plugin.mjs';
const commands = new Map(), writes=[], bindings=[];
const delay=ms=>new Promise(r=>setTimeout(r,ms));
let readback=0,canceled=0,focus=1;
let ready=false,generation=1,lateGeneration=0;
const requests=new Map(),frames=[];
await activate({commands:{register:(name,summary,fn,options)=>{
 assert(options?.inputSchema && Object.keys(options.inputSchema).length, `${name} must declare its own input schema`);
 commands.set(name,fn);
}},host:{call:async(name,args)=>{
 if(name==='overlay.hotkey.default.register'){bindings.push(args);return {};}
 if(name==='overlay.scene.outputs.list')return [{id:1,kind:'desktop.overlay',width:1920}];
 if(name==='overlay.page.create')return {page:10,view:11};
 if(name==='overlay.page.status')return {browserCreated:true,loading:false};
 if(name==='overlay.runtime.inventory'){await delay(10);return {views:[1,2,3].map(id=>({id,canFocus:true,visible:true,bound:true})),pages:[]};}
 if(name==='overlay.focus.get')return {view:focus};
 if(name==='overlay.scene.query')return {views:[1,2,3].map(id=>({id,surface:id})),surfaces:[1,2,3].map(id=>({id,generation:id===1?lateGeneration:generation}))};
 if(name==='overlay.focus.set'){focus=args.view;writes.push(['focus',focus]);}
 if(name==='overlay.view.update')writes.push(['visible',args.visible]);
 if(name==='overlay.view.frame.request'){requests.set(++readback,args.view);return {request:readback};}
 if(name==='overlay.view.frame.poll')return {ready,view:requests.get(args.request),width:1,height:1,data:'/////w=='};
 if(name==='overlay.page.event'&&args.method==='view-switcher.frame')frames.push(args.payload.view);
 if(name==='overlay.view.frame.cancel')++canceled;
 return {};
}}});
await delay(20);
assert.deepEqual(bindings.map(b=>b.id),['view-switcher.alt']);
assert.equal(bindings[0].key,83);assert.equal(bindings[0].modifiers,4);assert.equal(bindings[0].holdModifiers,4);
commands.get('view-switcher.active')(true);
commands.get('view-switcher.active')(true);commands.get('view-switcher.active')(true);
commands.get('view-switcher.active')(false);
await delay(50);
assert.equal(focus,3,'quick release must commit both queued S presses');
assert(!writes.some(([name,value])=>name==='visible'&&value),'already released session must not flash');
commands.get('view-switcher.active')(true);await delay(40);
assert(writes.some(([name,value])=>name==='visible'&&value));
commands.get('view-switcher.active')(false);await delay(40);
assert(canceled>0,'closing must cancel an outstanding frame');
assert.equal(commands.get('view-switcher.status')().active,false);
ready=true;frames.length=0;
commands.get('view-switcher.active')(true);await delay(60);
assert.deepEqual([...frames].sort(),[2,3],'unpainted View must not block ready thumbnails');
const unchanged=readback;await delay(300);
assert.equal(readback,unchanged,'unchanged surfaces must not be read back again');
lateGeneration=1;generation=2;await delay(300);
assert(frames.includes(1),'late first frame must produce a thumbnail');
assert.equal(frames.filter(view=>view===2).length,2,'changed content must refresh its thumbnail');
commands.get('view-switcher.active')(false);await delay(300);
const closed=readback;await delay(300);assert.equal(readback,closed,'closed switcher must stop readbacks');
console.log('PASS switcher ordering, frame cancellation, late/changed thumbnails, unchanged/closed readbacks, plugin-owned defaults');
