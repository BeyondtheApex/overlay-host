import React, {memo, useMemo} from 'react';
import hljs from 'highlight.js/lib/common';

// No language guessing or global source cache: memory belongs to the mounted
// code block, and oversized blocks remain selectable/copyable plain text.
const MAX_HIGHLIGHT_LENGTH = 32768;
const aliases = {'c++': 'cpp', 'c#': 'csharp', 'sh': 'bash', 'shell': 'bash'};
export const HighlightedCode = memo(function HighlightedCode({className, children, ...props}) {
  const source = String(children);
  const label = /(?:^|\s)language-([^\s]+)/.exec(className || '')?.[1]?.toLowerCase();
  const language = aliases[label] || label;
  const html = useMemo(() => {
    if (!language || ['text','txt','plaintext'].includes(language) || source.length > MAX_HIGHLIGHT_LENGTH || !hljs.getLanguage(language)) return null;
    try { return hljs.highlight(source, {language, ignoreIllegals: true}).value; }
    catch { return null; }
  }, [source, language]);
  // highlight.js escapes source HTML before emitting its own token spans.
  return html === null ? <code className={className} {...props}>{children}</code>
    : <code {...props} className={`${className || ''} hljs`} dangerouslySetInnerHTML={{__html: html}} />;
});
