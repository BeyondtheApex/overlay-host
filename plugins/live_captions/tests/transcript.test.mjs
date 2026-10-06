import {test} from 'node:test';
import assert from 'node:assert/strict';
import {segments,applyChanges} from '../web/transcript.mjs';
test('timing revisions never drop or duplicate text',()=>{
  const fixtures=[
    {text:'你好，世界。下一',tokens:[{text:'你好',speaker:0},{text:'世界',speaker:1}]},
    {text:' Yes, yes. Continuing unfinished',tokens:[{text:'Yes',speaker:0},{text:'yes',speaker:1},{text:'Continuing',speaker:-1}]},
    {text:'Model corrected this sentence.',tokens:[{text:'incorrect',speaker:2}]},
    {text:'声音 🎤 café — 你好',tokens:[]},
    {text:'hello hello',tokens:[{text:'hello',speaker:0},{text:'hello',speaker:2},{text:'hello',speaker:1}]},
  ];
  for(const item of fixtures)assert.equal(segments(item).map(s=>s.text).join(''),item.text);
});
test('revisions replace utterances, stale replies cannot regress them, resets clear old sessions',()=>{
  const items=new Map(),config={historyLimit:2};
  const update=(entries,reset=false)=>applyChanges(items,{items:entries,config,reset});
  update([{key:'a',change:1,text:'partial'}]);
  update([{key:'a',change:3,text:'final'},{key:'a',change:2,text:'stale'}]);
  assert.equal(items.size,1);assert.equal(items.get('a').text,'final');
  update([{key:'b',change:4},{key:'c',change:5}]);assert.deepEqual([...items.keys()],['b','c']);
  update([],true);assert.equal(items.size,0);
});
test('ABI zero speaker remains unknown, and trailing unaligned text is visible',()=>{
  const parts=segments({text:'Wait for me',tokens:[{text:'Wait',speaker:0},{text:'for',speaker:2}]});
  assert.equal(parts[0].speaker,0);assert.equal(parts[1].speaker,2);assert.equal(parts.at(-1).speaker,0);
  assert.equal(parts.map(p=>p.text).join(''),'Wait for me');
});
test('merged row deltas remove former rows and preserve the joined text',()=>{
  const items=new Map(),config={historyLimit:20};
  applyChanges(items,{reset:true,config,items:[{key:'a',change:1,text:'first'},{key:'b',change:2,text:'second'}]});
  applyChanges(items,{config,items:[{key:'a',change:3,text:'first second'},{key:'b',change:3,removed:true}]});
  assert.equal(items.size,1);assert.equal(items.get('a').text,'first second');
  applyChanges(items,{config,items:[{key:'a',change:2,removed:true}]});assert.equal(items.size,1);
});
