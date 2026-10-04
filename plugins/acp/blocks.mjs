// Bounded formatting units: completed paragraphs stay immutable while streaming.
// Very large paragraphs/code fences are divided into 4 KiB units.
export function appendBlocks(blocks, text, role, messageId) {
  let block=blocks.at(-1);
  if(!block || block.messageId!==messageId || block.sealed) {
    block={id:`${messageId}:0`,messageId,role,text:'',version:0};blocks.push(block);
  }
  for(const part of text.split(/(\n)/)) {
    if(!part)continue;
    let rest=part;
    while(rest) {
      const take=rest.slice(0,4096-block.text.length);rest=rest.slice(take.length);block.text+=take;block.version++;
      if(block.text.length>=4096 || /\n\n$/.test(block.text)) {
        block.sealed=true;
        // Preserve fenced-code rendering across bounded units.
        const fences=block.text.match(/^\s*```[^\n]*$/gm) || [];
        let fence=block.fence || '';
        for(const line of fences)fence=fence?'':line.trim();
        block.closingFence=fence;
        const number=Number(block.id.slice(block.id.lastIndexOf(':')+1))+1;
        block={id:`${messageId}:${number}`,messageId,role,text:'',version:0,fence};blocks.push(block);
      }
    }
  }
}
export function blockSource(block) {
  return (block.fence?block.fence+'\n':'')+block.text+(block.closingFence?'\n```':'');
}
export function visibleRange(offsets, top, height, overscan=500) {
  const lower=value=>{let lo=0,hi=offsets.length-1;while(lo<hi){const mid=(lo+hi+1)>>1;if(offsets[mid]<=value)lo=mid;else hi=mid-1;}return lo;};
  return [lower(Math.max(0,top-overscan)),Math.min(offsets.length-1,lower(top+height+overscan)+1)];
}
