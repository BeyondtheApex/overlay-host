// Timing tokens may lag the text. Partition the full text without discarding it.
export function segments(item) {
  const text=item.text||'',result=[];let at=0;
  const add=(value,speaker=0,flags=0)=>{
    if(!value)return;
    const previous=result.at(-1);
    if(previous&&previous.speaker===speaker&&previous.flags===flags)previous.text+=value;
    else result.push({text:value,speaker,flags});
  };
  for(const token of item.tokens||[]) {
    const word=(token.text||'').trim();
    if(!word)continue;
    const start=text.indexOf(word,at);
    if(start<0)continue;
    add(text.slice(at,start));
    add(text.slice(start,start+word.length),Math.max(0,token.speaker||0),token.flags);
    at=start+word.length;
  }
  add(text.slice(at));
  for(let i=1;i<result.length;i++)
    if(result[i].speaker===0&&/^[\s\p{P}]*$/u.test(result[i].text)){
      result[i-1].text+=result[i].text;result.splice(i--,1);
    }
  return result;
}
export function applyChanges(items,snapshot) {
  if(snapshot.reset)items.clear();
  for(const item of snapshot.items) {
    const old=items.get(item.key);
    if(!old||item.change>old.change){if(item.removed)items.delete(item.key);else items.set(item.key,item);}
  }
  while(items.size>snapshot.config.historyLimit)items.delete(items.keys().next().value);
  return items;
}
export function speakerKey(item,speaker) {return item.stream+':'+speaker;}
export function hue(key) {
  let hash=2166136261;for(const c of key)hash=Math.imul(hash^c.codePointAt(0),16777619)>>>0;
  hash^=hash>>>16;hash=Math.imul(hash,0x85ebca6b)>>>0;hash^=hash>>>13;
  hash>>>=0;
  return hash%360;
}
