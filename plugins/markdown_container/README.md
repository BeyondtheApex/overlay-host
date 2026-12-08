# Markdown Container

`markdown-container` is a built-in script plugin that owns a CEF Page for
rendering Markdown. The page uses `react-markdown`, `remark-gfm`,
`remark-math`/KaTeX, and Mermaid. Links navigate the content Page directly.
A non-focusing auxiliary toolbar remains visible with back, forward, reload,
return-to-Markdown, pause/resume, tab selection, and hide buttons.
The toolbar uses the host's generic owner-edge layout: its width follows the
content View, its height stays at 52 scene units, and its browser viewport
reflows on resize. Owner movement and rotation still apply without stretching
the controls. It uses the same auxiliary input model as View Editor.

Commands:

- `markdown-container.show` creates the Page when needed and accepts
  `{markdown, width, height, autoScroll, scrollSpeed, scrollPause}`.
- `markdown-container.update` changes the Markdown or those scroll settings.
- `markdown-container.autoscroll` accepts a boolean or the scroll settings.
- `markdown-container.resume` enables scrolling again and restarts at the top.
- `markdown-container.back`, `.forward`, `.reload`, `.home` control navigation.
- `markdown-container.tab.create` accepts `{tabId, title, markdown, activate}`
  plus scroll settings. `activate` defaults to true.
- `markdown-container.tab.update` updates the specified tab without selecting
  it; use `activate: true` to select it too. Supply `blockId` alongside `markdown`
  to update one named block: a new ID appends, an existing ID replaces that block
  in its original position. Repeated deliveries do not duplicate content.
  Existing unstructured content is retained before the first named block.
  Omit `blockId` when supplying `markdown` to replace the entire document.
  Blocks render independently, so unfinished Markdown cannot consume later
  blocks; earlier rendered content and selection survive appending a new block.
  Status, errors and action controls still describe the current tab operation.
- `markdown-container.tab.select` / `.tab.close` accept `{tabId}`;
  `.tab.list` returns tabs and the current selection. Hover or focus a tab to
  reveal its close button. Closing the last tab replaces it with an empty tab;
  closing the active tab selects its right neighbour, or the left at the end.
- `markdown-container.hide`, `markdown-container.destroy`, and
  `markdown-container.status` control and inspect the container.

The initial Page uses normal View layering without forced topmost or elevated
scene ordering. Its auxiliary toolbar follows the owner's stacking.
The initial Page is centered on the desktop overlay; `width` and `height` apply
when that Page is first created. Later View transforms, resizing, visibility,
and placement remain host managed through the normal scene/View commands.
Initial auto-scroll is 18 CSS pixels/second. At the bottom it pauses for
1200 ms, then repeats. Pointer down, wheel, touch, or key down pauses it;
the toolbar button explicitly resumes it. Each tab retains its own content
and scroll settings. Reload/back restores the latest content from the plugin.
Tab content (including named block IDs), selection, scroll settings and open/closed state are saved after
commands in the current profile's `plugins/data/markdown-container/session.json`.
An open container is recreated at startup. The primary View binds the stable
host key `plugin:markdown-container:container`; the host restores its complete
transform, opacity, visibility, interaction, topmost and zoom from `views.json`.
The auxiliary toolbar follows its owner and is never persisted independently.
Hide keeps the session available; destroy keeps the tabs but prevents auto-open.
Images use normal browser image requests, preserving the original URL.

Fenced code uses highlight.js common languages (including C/C++, C#, JavaScript,
TypeScript, Python, Java, JSON, HTML, CSS, SQL and shell). Specify the language
after the opening fence. Unknown/unlabelled blocks and blocks over 32,768
characters remain plain text; no automatic language detection is performed.
Copy always preserves the original code. Highlights are memoized per mounted
block, with no global content cache. Switching/closing tabs unmounts the old
document, action forms/dialogs and polling, and releases its rendered content.
Tab deletion removes its stored content but does not delete caller-owned Agent
sessions or shared action records. A later explicit update to the same tab ID
can create it again, as defined by `tab.update`.

AI/CLI usage (one JSON request per stdin line; no shell argument escaping):

```json
{"command":"markdown-container.show","arguments":{"markdown":"# Hello\n\n$E=mc^2$","width":720,"height":480}}
{"command":"markdown-container.tab.create","arguments":{"tabId":"notes","title":"Notes","markdown":"# Notes","activate":false}}
{"command":"markdown-container.tab.update","arguments":{"tabId":"notes","markdown":"# Updated notes"}}
{"command":"markdown-container.tab.update","arguments":{"tabId":"notes","blockId":"result-1","markdown":"# First result"}}
{"command":"markdown-container.tab.update","arguments":{"tabId":"notes","blockId":"result-2","markdown":"# Next result"}}
{"command":"markdown-container.tab.select","arguments":{"tabId":"notes"}}
```

Send these to `overlay_cli --stdio`. UI commands return promptly; creation
and rendering are asynchronous. `markdown-container.status` exposes the Page,
View IDs and last error. Navigation history belongs to the content Page;
Markdown tabs store separate documents, not separate external browser sessions.

The committed `app.js`, `app.css`, and `assets/` files are the runtime bundle.
Run `npm ci` followed by `npm run build` in this directory when changing the
React page. CMake packages only runtime assets, excluding node_modules.
`node tests/markdown_container_runtime_test.mjs build/overlay_host.exe`
uses an isolated profile and local test site to verify real pointer input,
rendering, navigation, scrolling, geometry, and existing shortcut behavior.
Stop the normal host before running this test; it needs ports 43127/9222.
Set `OVERLAY_TEST_NETWORK_IMAGE=1` to include an external HTTPS image load/reload.
