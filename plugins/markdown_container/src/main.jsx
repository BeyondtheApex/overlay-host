import React, {memo,useEffect, useRef, useState} from 'react';
import {createRoot} from 'react-dom/client';
import ReactMarkdown,{defaultUrlTransform} from 'react-markdown';
import {ActionGroup,InternalActionLink,actionHref} from './actions.jsx';
import {HighlightedCode} from './highlight.jsx';
import rehypeKatex from 'rehype-katex';
import remarkGfm from 'remark-gfm';
import remarkMath from 'remark-math';
import mermaid from 'mermaid';
import 'katex/dist/katex.min.css';
import './styles.css';

mermaid.initialize({startOnLoad: false, securityLevel: 'strict', theme: 'neutral', suppressErrorRendering: true});

let mermaidId = 0;
function MermaidBlock({source}) {
  const [svg, setSvg] = useState('');
  const [error, setError] = useState('');
  useEffect(() => {
    let active = true;
    const id = `markdown-mermaid-${++mermaidId}`;
    setSvg('');
    setError('');
    mermaid.render(id, source).then(result => {
      if (active) setSvg(result.svg);
    }).catch(reason => {
      if (active) setError(String(reason?.message || reason));
    }).finally(() => {
      // Mermaid may leave its temporary render container after a rejection.
      // Wait for the render to settle before removing nodes it is still using.
      document.getElementById(`d${id}`)?.remove();
      document.getElementById(`i${id}`)?.remove();
    });
    return () => { active = false; };
  }, [source]);
  if (error) return <pre className="diagram-error">Mermaid: {error}</pre>;
  return svg ? <div className="mermaid" dangerouslySetInnerHTML={{__html: svg}} /> : <div className="diagram-loading" />;
}

// Stable component identities let unchanged code blocks keep their memoized
// highlights when another part of a streaming document changes.
const markdownComponents = {
      code({className, children, node, ...props}) {
        const language = /language-([^\s]+)/.exec(className || '')?.[1];
        const source = String(children).replace(/\n$/, '');
        if (language === 'mermaid') return <MermaidBlock source={source} />;
        return <HighlightedCode className={className} {...props}>{children}</HighlightedCode>;
      },
      a({children, href, node, ...props}) {
        if(actionHref(href))return <InternalActionLink href={href}>{children}</InternalActionLink>;
        return <a href={href} {...props}>{children}</a>;
      },
      pre({children,node,...props}) {return <CodeBlock {...props}>{children}</CodeBlock>;},
      img({alt, src, node, ...props}) {
        return <img alt={alt || ''} src={src} loading="lazy" decoding="async" {...props} />;
      },
};
const MarkdownContent=memo(function MarkdownContent({markdown}) {
  return <ReactMarkdown
    urlTransform={url=>actionHref(url)?url:defaultUrlTransform(url)}
    remarkPlugins={[remarkGfm, remarkMath]}
    rehypePlugins={[rehypeKatex]}
    components={markdownComponents}
  >{markdown}</ReactMarkdown>;
});

function CodeBlock({children,...props}) {
  const code=useRef(),[status,setStatus]=useState('');
  const copy=async()=>{try{
    const text=code.current?.textContent??'';
    if(navigator.clipboard?.writeText)await navigator.clipboard.writeText(text);
    else {const active=document.activeElement,selection=window.getSelection(),ranges=Array.from({length:selection.rangeCount},(_,i)=>selection.getRangeAt(i).cloneRange());const input=document.createElement('textarea');input.value=text;input.style.cssText='position:fixed;left:-9999px';document.body.append(input);input.select();const ok=document.execCommand('copy');input.remove();active?.focus();selection.removeAllRanges();ranges.forEach(r=>selection.addRange(r));if(!ok)throw Error('复制失败，请选中后按 Ctrl+C');}
    setStatus('已复制');
  }catch(e){setStatus(e.message);}};
  return <div className="code-block"><button onClick={copy} title={status||'复制完整代码'}>{status||'复制'}</button><pre {...props} ref={code}>{children}</pre></div>;
}

function App() {
  const [content, setContent] = useState({tabs: [{id: 'main', title: 'Main', markdown: '', autoScroll: true, scrollSpeed: 18, scrollPause: 1200}], activeTab: 'main'});
  const viewport = useRef(null);
  const current = content.tabs?.find(tab => tab.id === content.activeTab) || content.tabs?.[0] || {markdown: '', autoScroll: true, scrollSpeed: 18, scrollPause: 1200};
  useEffect(() => {
    const unsubscribe = window.overlayHostBridge?.subscribe(event => {
      if (event.method !== 'markdown-container.update') return;
      const next = event.payload || {};
      setContent(current => ({...current, ...next, tabs: next.tabs || current.tabs,
        activeTab: next.activeTab || current.activeTab}));
    });
    void window.overlayHostBridge?.request('markdown-container.ready', {});
    return () => unsubscribe?.();
  }, []);
  useEffect(() => {
    if (viewport.current) viewport.current.scrollTop = 0;
  }, [content.activeTab, content.resumeToken]);
  useEffect(() => {
    const element = viewport.current;
    if (!element || !current.autoScroll) return undefined;
    let frame = 0;
    let last = performance.now();
    let pauseUntil = 0;
    let position = element.scrollTop;
    const tick = now => {
      const elapsed = Math.min(0.1, Math.max(0, (now - last) / 1000));
      last = now;
      const maximum = element.scrollHeight - element.clientHeight;
      if (pauseUntil) {
        if (now >= pauseUntil) { element.scrollTop = position = 0; pauseUntil = 0; }
      } else if (maximum > 1) {
        position += Number(current.scrollSpeed) * elapsed;
        element.scrollTop = position;
        if (element.scrollTop >= maximum - 0.5) {
          element.scrollTop = maximum;
          pauseUntil = now + Math.max(1, Number(current.scrollPause));
        }
      }
      frame = requestAnimationFrame(tick);
    };
    frame = requestAnimationFrame(tick);
    return () => cancelAnimationFrame(frame);
  }, [current.autoScroll, current.scrollSpeed, current.scrollPause, current.markdown, content.activeTab, content.resumeToken]);
  const stopOnInteraction = () => {
    if (!current.autoScroll) return;
    setContent(value => ({...value, tabs: value.tabs.map(tab => tab.id === value.activeTab ? {...tab, autoScroll: false} : tab)}));
    void window.overlayHostBridge?.request('markdown-container.autoscroll', {autoScroll: false});
  };
  return <div className="surface"><div className="viewport" ref={viewport}
    onPointerDown={stopOnInteraction} onWheel={stopOnInteraction} onTouchStart={stopOnInteraction}
    onKeyDown={stopOnInteraction} tabIndex={0}><article className="markdown" key={content.activeTab}>
    {current.blocks ? current.blocks.filter(block=>block.markdown).map(block=>
      <section className="markdown-block" key={block.id} data-block-id={block.id}>
        <MarkdownContent markdown={block.markdown} />
      </section>) : <MarkdownContent markdown={current.markdown} />}
    {current.status && !['completed','waiting'].includes(current.status)&&<div className="delivery-status" role="status">{{running:'正在处理…',permission:'等待授权',error:'处理失败',cancelled:'已取消',interrupted:'上次处理已中断'}[current.status]||current.status}</div>}
    {current.error&&<p className="action-error" role="alert">{current.error}</p>}
    {current.controls?.map(action=><ActionGroup key={action.id} descriptor={action}/>)}
    {current.interaction&&<ActionGroup key={current.interaction.id} descriptor={current.interaction}/>}</article></div></div>;
}

createRoot(document.getElementById('root')).render(<App />);
