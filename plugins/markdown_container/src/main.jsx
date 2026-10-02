import React, {useEffect, useRef, useState} from 'react';
import {createRoot} from 'react-dom/client';
import ReactMarkdown from 'react-markdown';
import rehypeKatex from 'rehype-katex';
import remarkGfm from 'remark-gfm';
import remarkMath from 'remark-math';
import mermaid from 'mermaid';
import 'katex/dist/katex.min.css';
import './styles.css';

mermaid.initialize({startOnLoad: false, securityLevel: 'strict', theme: 'neutral'});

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
    });
    return () => { active = false; };
  }, [source]);
  if (error) return <pre className="diagram-error">Mermaid: {error}</pre>;
  return svg ? <div className="mermaid" dangerouslySetInnerHTML={{__html: svg}} /> : <div className="diagram-loading" />;
}

function MarkdownContent({markdown}) {
  return <ReactMarkdown
    remarkPlugins={[remarkGfm, remarkMath]}
    rehypePlugins={[rehypeKatex]}
    components={{
      code({className, children, node, ...props}) {
        const language = /language-(\w+)/.exec(className || '')?.[1];
        const source = String(children).replace(/\n$/, '');
        if (language === 'mermaid') return <MermaidBlock source={source} />;
        return <code className={className} {...props}>{children}</code>;
      },
      a({children, href, node, ...props}) {
        return <a href={href} {...props}>{children}</a>;
      },
      img({alt, src, node, ...props}) {
        return <img alt={alt || ''} src={src} loading="lazy" decoding="async" {...props} />;
      },
    }}
  >{markdown}</ReactMarkdown>;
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
  }, [content.activeTab, current.markdown, content.resumeToken]);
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
    onKeyDown={stopOnInteraction} tabIndex={0}><article className="markdown"><MarkdownContent markdown={current.markdown} /></article></div></div>;
}

createRoot(document.getElementById('root')).render(<App />);
