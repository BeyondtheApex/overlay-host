import React,{useEffect,useState} from 'react';
import {createPortal} from 'react-dom';
const request=(name,args)=>window.overlayHostBridge.request(name,args);
export const actionHref=href=>/^overlay-action:\/\/([a-f0-9-]{36})\/(\d+)$/.exec(href??'');

export function ActionGroup({descriptor,selectedChoice}) {
  const loading=()=>({id:descriptor?.id,status:'loading',choices:[],question:''});
  const [action,setAction]=useState(loading),[values,setValues]=useState({}),[error,setError]=useState(''),[sending,setSending]=useState(false);
  const [choiceId,setChoiceId]=useState(selectedChoice??null);
  useEffect(()=>{setAction(loading());setValues({});setError('');setSending(false);setChoiceId(selectedChoice??null);},[descriptor?.id]);
  useEffect(()=>setChoiceId(selectedChoice??null),[selectedChoice]);
  useEffect(()=>{
    if(!descriptor?.id)return;
    let active=true,timer;
    const refresh=async()=>{try{const next=await request('command-templates.action.resolve',{id:descriptor.id});if(!active)return;setAction(next);if(['open','submitting'].includes(next.status))timer=setTimeout(refresh,1000);}catch(e){if(active)setError(e.message);}};
    void refresh();return()=>{active=false;clearTimeout(timer);};
  },[descriptor?.id]);
  const submit=async choice=>{
    if(sending || action.status!=='open')return;
    if(choice.fields.length && choiceId!==choice.id){setChoiceId(choice.id);setError('');return;}
    setSending(true);setError('');
    try{setAction(await request('command-templates.action.submit',{id:action.id,choiceId:choice.id,values:values[choice.id]??{}}));}
    catch(e){setError(e.message);}finally{setSending(false);}
  };
  if(!action?.id)return null;
  const disabled=sending||action.status!=='open',selected=action.choices?.find(c=>c.id===choiceId);
  const status={submitting:'正在提交…',submitted:'已提交',expired:'操作已过期',revoked:'已被新回复替代',interrupted:'上次提交中断，请检查结果后重新发起',failed:'操作失败'}[action.status];
  return <section className="action-group" aria-label="交互选项">
    <p>{action.question}</p><div className="action-choices">{action.choices?.map(choice=><a key={choice.id} href={choice.href} aria-disabled={disabled} onClick={e=>{e.preventDefault();void submit(choice);}}>{choice.label}</a>)}</div>
    {selected?.fields?.length>0 && !disabled && <form onSubmit={e=>{e.preventDefault();void submit(selected);}}>
      {selected.fields.map(field=><label key={field.name}>{field.label}{field.type==='boolean'?<input type="checkbox" checked={values[selected.id]?.[field.name]??false} onChange={e=>setValues(v=>({...v,[selected.id]:{...v[selected.id],[field.name]:e.target.checked}}))}/>:<input autoFocus name={field.name} type={field.type==='number'?'number':'text'} placeholder={field.placeholder} required={field.required} maxLength={field.maxLength??4000} min={field.minimum} max={field.maximum} value={values[selected.id]?.[field.name]??''} onChange={e=>setValues(v=>({...v,[selected.id]:{...v[selected.id],[field.name]:field.type==='number'&&e.target.value!==''?Number(e.target.value):e.target.value}}))}/>}</label>)}<button type="submit">发送</button>
    </form>}
    {(status||error||action.error)&&<p role="status" className={error||action.error?'action-error':'action-status'}>{error||action.error||status}</p>}
  </section>;
}

export function InternalActionLink({href,children}) {
  const [descriptor,setDescriptor]=useState(null),[error,setError]=useState(''),[busy,setBusy]=useState(false);
  const match=actionHref(href);
  return <><a href={href} aria-disabled={busy} onClick={async e=>{e.preventDefault();if(busy)return;setBusy(true);try{let action=await request('command-templates.action.resolve',{id:match[1]});const choice=action.choices.find(c=>c.id===match[2]);if(!choice)throw Error('选项不存在');if(!choice.fields.length&&action.status==='open')action=await request('command-templates.action.submit',{id:action.id,choiceId:choice.id});setDescriptor(action);setError('');}catch(e){setError(e.message);}finally{setBusy(false);}}}>{children}</a>{error&&<span role="alert">{error}</span>}{descriptor&&createPortal(<div className="action-dialog" role="dialog" aria-modal="true" aria-label="补充信息"><button onClick={()=>setDescriptor(null)}>关闭</button><ActionGroup descriptor={descriptor} selectedChoice={match[2]}/></div>,document.body)}</>;
}
