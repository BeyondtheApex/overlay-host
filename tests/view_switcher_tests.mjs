import assert from 'node:assert/strict';
import {activate} from '../plugins/view_switcher/plugin.mjs';
const commands = new Map(), writes=[], bindings=[];
const delay=ms=>new Promise(r=>setTimeout(r,ms));
let readback=0,canceled=0,focus=1;
await activate({commands:{register:(name,summary,fn)=>commands.set(name,fn)},host:{call:async(name,args)=>{
 if(name==='overlay.hotkey.default.register'){bindings.push(args);return {};}
 if(name==='overlay.scene.outputs.list')return [{id:1,kind:'desktop.overlay',width:1920}];
 if(name==='overlay.page.create')return {page:10,view:11};
 if(name==='overlay.page.status')return {browserCreated:true,loading:false};
 if(name==='overlay.runtime.inventory'){await delay(10);return {views:[1,2,3].map(id=>({id,canFocus:true,visible:true,bound:true})),pages:[]};}
 if(name==='overlay.focus.get')return {view:focus};
 if(name==='overlay.focus.set'){focus=args.view;writes.push(['focus',focus]);}
 if(name==='overlay.view.update')writes.push(['visible',args.visible]);
 if(name==='overlay.view.frame.request')return {request:++readback};
 if(name==='overlay.view.frame.poll')return {ready:false};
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
console.log('PASS switcher ordering, no stale flash, frame cancellation, plugin-owned defaults');
