// Presentation only: retain every message; fold intermediate work per turn.
export function turnView(messages,turn,expanded=new Map()){
  const groups=[];let group,legacy='';
  for(const message of messages){
    if(message.role==='user' && !message.turnId)legacy=message.id;
    const key=message.turnId || legacy || (['tool','thought'].includes(message.role)?'legacy-work':group?.legacyWork?'legacy-work':message.id);
    if(!group || group.id!==key){group={id:key,messages:[],legacyWork:key==='legacy-work'};groups.push(group);}
    group.messages.push(message);
  }
  const result=[];
  for(const group of groups){
    const running=group.id===turn?.id && turn.status==='running';
    const lastAssistant=group.messages.findLastIndex(message=>message.role==='assistant');
    const lastAction=group.messages.findLastIndex(message=>['tool','thought'].includes(message.role));
    // Consecutive assistant messages at the end can be separate content blocks.
    let finalStart=lastAssistant>lastAction?lastAssistant:group.messages.length;
    while(finalStart>0 && group.messages[finalStart-1].role==='assistant')finalStart--;
    const work=group.messages.filter((message,index)=>['tool','thought'].includes(message.role) || (message.role==='assistant' && index<finalStart));
    if(!work.length){result.push(...group.messages.map(message=>({message})));continue;}
    const open=expanded.get(group.id) ?? running,workIds=new Set(work.map(message=>message.id));
    const tools=work.filter(message=>message.role==='tool').length;
    let status=running?'正在处理':'已完成';
    if(group.id===turn?.id)status=({error:'处理失败',cancelled:'已停止',interrupted:'已中断'})[turn.status] || status;
    let duration='';
    if(group.id===turn?.id && turn.finishedAt && turn.startedAt){const seconds=Math.max(0,Math.round((turn.finishedAt-turn.startedAt)/1000));duration=seconds>=60?`${Math.floor(seconds/60)} 分 ${seconds%60} 秒`:`${seconds} 秒`;}
    let inserted=false;
    for(const message of group.messages){
      if(workIds.has(message.id)){
        if(!inserted){result.push({summary:true,id:group.id,open,running,text:`${open?'⌄':'›'} ${status}${duration?' · '+duration:''}${tools?' · '+tools+' 项操作':''}`,count:work.length});inserted=true;}
        if(open)result.push({message,process:true});
      }else result.push({message});
    }
  }
  return result;
}
