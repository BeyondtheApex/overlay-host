// ACP-owned result contracts; host and gateway only transport/validate them.
const f=(type,description,extra={})=>({type,description,...extra});
const object=(properties,required=Object.keys(properties),extra={})=>({type:'object',properties,required,additionalProperties:false,...extra});
const array=(items,description)=>f('array',description,{items});
const id=f('string','Local ACP session identifier.');
const current=f(['string','null'],'Current local session ID, or null when none is selected.');
const page=f('integer','Host Page ID; zero means no ACP page exists.',{minimum:0});
const view=f('integer','Host View ID; zero means no ACP view exists.',{minimum:0});
const visible=f('boolean','Whether the ACP page is shown.');
const tools=array(f('string','Explicitly selected Overlay command name.'),'MCP tool allowlist for this session.');
const turn=object({
  id:f('string','Local turn UUID.'),status:f('string','Turn lifecycle state.',{enum:['running','completed','cancelled','error','interrupted']}),
  startedAt:f('number','Turn start timestamp in Unix milliseconds.'),finishedAt:f('number','Turn completion timestamp in Unix milliseconds.'),
  stopReason:f('string','Agent-provided ACP stop reason.'),error:f('string','Failure diagnostic, when present.'),
  deliveryStatus:f('string','Result delivery lifecycle: running, completed or error.'),deliveryError:f('string','Last result delivery error, independent of Agent completion.'),interactionId:f('string','Opaque pending callback group ID.'),
  cancelRequested:f('boolean','Whether the caller requested cancellation.')
},['id','status','startedAt']);
const nullableTurn={anyOf:[turn,{type:'null'}],description:'Most recent turn, or null if the session has never been prompted.'};
const session=object({id,title:f('string','Display title.'),createdAt:f('number','Creation timestamp in Unix milliseconds.'),
  kind:f('string','chat or ask collection.',{enum:['chat','ask']}),updatedAt:f('number','Last activity in Unix milliseconds.'),archivedAt:f(['number','null'],'Local archive timestamp, or null.'),
  cwd:f('string','Agent working directory.'),additionalDirectories:array(f('string','Absolute additional root.'),'Additional session roots.'),connection:f('string','Agent connection state.'),tools,status:f('string','Local session lifecycle state.'),turn:nullableTurn,
  messageCount:f(['integer','null'],'Number of saved messages; null for legacy history not yet opened.',{minimum:0})});
const collection=object({kind:f('string','Selected chat or ask collection.'),archived:f('boolean','Whether this page lists archives.'),limit:f('integer','Page size.'),
  nextCursor:f(['string','null'],'Cursor for the next page, or null.'),revision:f('integer','Local summary revision used to refresh a visible page.'),
  counts:object({chat:f('integer','Active normal sessions.'),ask:f('integer','Active Ask sessions.'),archived:f('integer','Local archived sessions.')})});
const permission=object({id:f('string','Permission request UUID used by acp.permission.respond.'),sessionId:id,
  params:f('object','Agent-defined ACP permission request, including the offered options; extension fields are retained.',{additionalProperties:true})});
const message=object({id:f('string','Stable message UUID.'),role:f('string','Message role: user, assistant, thought, tool or system.'),
  content:f('string','Accumulated message text.'),at:f('number','Message timestamp in Unix milliseconds.'),turnId:f('string','Associated turn UUID.'),
  toolCallId:f('string','Agent tool-call ID for a tool message.'),revision:f('integer','Tool detail revision.'),toolSummary:f('object','Compact tool status; read details separately.',{additionalProperties:true}),tool:f('object','Merged ACP tool-call notifications; Agent extensions are retained.',{additionalProperties:true})
},['id','role','content','at']);
export const config=object({command:f('string','Agent executable or ACP adapter.'),args:array(f('string','One process argument.'),'Process argv.'),
  cwd:f('string','Default working directory.'),env:f('object','Environment overrides.',{additionalProperties:{type:'string'}}),
  width:f('integer','ACP page viewport width in pixels.'),height:f('integer','ACP page viewport height in pixels.'),
  port:f('integer','Overlay control-server port; defaults to 43127 when absent.'),
  requestTimeoutMs:f('integer','ACP request timeout in milliseconds.'),turnTimeoutMs:f('integer','Complete turn timeout in milliseconds.')
},['command','args','cwd','env','width','height','requestTimeoutMs','turnTimeoutMs']);
export const state=object({page,view,visible,current,collection,error:f('string','Latest local UI or persistence error; empty means none.'),
  session:f(['object','null'],'Current session settings and Agent-advertised capability/configuration metadata; no history.',{additionalProperties:true}),clientCapabilities:f('object','Capabilities implemented and advertised by this ACP client.',{additionalProperties:true}),sessions:array(session,'Local session summaries without full message history.'),permissions:array(permission,'Pending Agent permission requests.')});
export const created=object({sessionId:id,current,tools});
export const selected=object({sessionId:current});
export const history=object({sessionId:id,start:f('integer','Zero-based index of the first returned message.'),
  total:f('integer','Total message count in this session.'),messages:array(message,'Requested history slice.')});
export const turnStatus=object({sessionId:id,turn:nullableTurn});
export const accepted=object({sessionId:id,turnId:f('string','Accepted turn UUID.'),status:{const:'accepted',description:'Prompt accepted asynchronously; poll acp.turn.status for completion.'}});
export const cancelled=object({sessionId:id,canceled:f('boolean','True if a running turn was asked to cancel; false if idle.')});
export const permissionAnswered=object({requestId:f('string','Permission request UUID that was answered.')});
export const deleted=object({current});
export const shown=object({page,view,visible});
export const hidden=object({visible});
export const operationAccepted=object({sessionId:id,status:{const:'accepted',description:'Operation accepted; state events report readiness or error.'}});
export const messageDetails=object({messageId:f('string','Local tool message ID.'),tool:f('object','Agent-provided tool content, input, output, locations and metadata.',{additionalProperties:true}),revision:f('integer','Tool revision.'),output:f('string','Requested terminal output page.'),start:f('integer','Inclusive output offset.'),end:f('integer','Exclusive output offset.'),total:f('integer','Retained terminal output characters.'),dropped:f('integer','Characters dropped from bounded output retention.')});
export const toolsCatalog=object({tools:array(object({name:f('string','Eligible Overlay command name.'),summary:f('string','Command owner description.')}),'Commands available for explicit selection, excluding IME and internal commands.')});
export const provider=object({kind:f('string','Detected adapter: generic or codex.'),home:f('string','Explicit Codex configuration home, if known.'),webSearch:f('string','CODEX_CONFIG search override or inherit.'),fileWebSearch:f(['string','null'],'Top-level web_search from the explicitly configured home; null when unknown.'),initialMode:f('string','INITIAL_AGENT_MODE override or inherit.')},['kind']);
export const remoteList=f('object','ACP session/list response with remote sessions and optional nextCursor; Agent extensions retained.',{additionalProperties:true});
export const protocolResult=f('object','Agent-defined ACP response; extension fields and provider descriptors are retained.',{additionalProperties:true});
