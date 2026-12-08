# ACP 插件

ACP v1 stdio 客户端。Agent 在用户连接会话或首次提问时自动启动，无需先启动服务或输入服务网址。每个会话有独立连接；当前会话只是 UI / 默认命令目标，其他插件仍然决定提示词、会话类型和工具集合。

## 面板

- 普通可交互 View，`topmost:false`，使用宿主默认层级，不覆盖 IME 的置顶策略。
- 收起式会话栏、全宽消息区、固定底部输入框；360–1200 px 布局测试。所有选择器使用面板内 DOM 列表，支持搜索、键盘与分组选项，不使用 CEF 原生下拉窗口；长指令说明不会撑出 View。
- 会话栏分为「会话 / Ask / 归档」，每页 50 条，支持首页、上一页、下一页。Ask 行可归档或恢复；归档历史可查看，恢复后才能继续提问。「设置 → Ask 管理」及独立设置页提供定期整理策略。
- 「设置 → 会话」动态显示 Agent 提供的模型、权限、推理强度、计划模式及其他 select / boolean 配置。分组选项和描述原样保留，服务端返回的新完整列表替换旧列表。没有 configOptions 时兼容旧 modes / models。
- 「设置 → Agent 启动」提供程序、参数、默认工作目录、环境变量、超时、端口和初始尺寸。敏感环境变量默认遮蔽。独立插件设置页复用同一实现，并提供打开 ACP 面板的按钮。
- 「设置 → 能力」区分 Agent 宣告的能力、本客户端实现和未提供的功能，展示登录入口、供应商配置、子 Agent 状态及原始能力声明。
- 会话名称、主工作目录、附加目录和明确的 Overlay 工具选择；不默认勾选任何工具。运行中的会话禁止修改根目录和工具。
- 本地历史、Agent 远端历史、导入、分支、断开、删除；远端永久删除必须在 UI 单独勾选。所有可选方法按协商能力检查。
- 工具卡可打开输入、文本结果、文件 diff、路径、终端输出、退出状态与扩展信息。权限请求显示 Agent 操作及真实选项，不能提交 Agent 没有提供的选项。
- 计划、上下文用量 / 成本、Agent 斜杠指令。支持声明 steering 扩展的 Agent 在运行中追加文本指令。
- 附件按 promptCapabilities 提供：图片、音频、文本文件；支持资源 URI。输入框接收用户 Ctrl+V 粘贴的图片，显示缩略图并可移除；支持不填写文本直接发送图片。不主动读取剪贴板，不自动提交图片，也不改变普通文本粘贴。每轮最多 8 个附件，编码后的总量限制 12 MB。

## 三种设置不要混淆

1. **ACP 会话配置**：`session/set_config_option` 是首选通用接口，具体项目及可选值由 Agent 返回。ACP 没有通用的 `webSearch=true`、`executeCommands=true` 或解除沙箱接口。
2. **Agent 启动配置**：可执行文件、参数、环境变量和本地配置由所选 Agent / adapter 解释。保存启动配置会断开空闲连接；改变 Agent 身份的参数后需要新会话，不把旧历史悄悄交给另一配置。
3. **Overlay MCP 工具**：每个会话的显式允许列表，与 Agent 自带的 shell / 文件工具不同。工具 Schema 仍由命令所属插件 / 宿主模块注册；ACP 不复制业务 Schema。

Codex adapter 的 UI 支持 `CODEX_CONFIG.web_search`（继承 / disabled / cached / live）和 `INITIAL_AGENT_MODE`。只更新这两个选定的字段，不覆盖其他 CODEX_CONFIG 配置。不改写 CODEX_HOME 下的配置文件，也不会切回用户默认 `.codex`。

网页搜索是模型供应商提供的服务端工具；设为 live 并不保证 DeepSeek 或其他供应商实现它。命令出网是另一层权限。实测 codex-acp 2.1.1 的沙箱由模式设置控制，工作区模式显式设置 networkAccess=false，因此不提供会被覆盖的 `sandbox_workspace_write.network_access` 开关。用户可在会话模式中选择 Agent 实际支持的权限策略。附加目录只扩展根目录列表，不等于解除沙箱。

主工作目录与 CODEX_HOME 不同；前者决定项目上下文，后者存放配置 / 会话等数据。已连接会话不能修改主目录；附加目录变更会在下次 load / resume 时发送完整列表。

## 命令

- `acp.config.get / set`：启动配置（不作为默认可选 MCP 工具）。
- `acp.provider.get / set`：检测 adapter 与设置 Codex 搜索 / 初始模式覆盖。
- `acp.session.create {id?,kind?,title?,cwd?,additionalDirectories?,tools?,makeCurrent?}`：`kind` 为 `chat` / `ask`，默认普通会话。
- `acp.session.list {kind?,archived?,limit?,cursor?}`：默认普通未归档会话、每页 50 条（上限 100）。`collection.nextCursor` 只用于同一分类及归档筛选；`collection.counts` 为分类总数。`acp.session.current.get / set` 选择默认目标。
- `acp.session.archive {sessionId,archived}`：归档 / 恢复空闲 Ask，不删除 Agent 历史。
- `acp.ask.settings.get / set`：本地 Ask 整理策略；`acp.ask.cleanup`：立即执行一批已保存的策略。关闭定期整理仍可手动执行；返回 `hasMore` 时可再次点击继续，开启定期整理时后台自动续批。
- `acp.session.connect {sessionId?}`：立即接受；异步拉起 Agent、初始化并建立 / 恢复远端会话。UI 从 state 读取 connection / busy / connectionError。
- `acp.session.configure {sessionId?,kind?,title?,cwd?,additionalDirectories?,tools?}`：可纠正会话分类；归档须先恢复再转普通会话。
- `acp.session.option.set {sessionId?,configId,value}`：只接受实际提供的选项；布尔值不会转换成字符串。旧模式和模型分别使用 `legacy:mode` / `legacy:model`。
- `acp.session.disconnect`、`acp.session.fork`、`acp.session.delete {sessionId,remote?}`。
- `acp.remote.list {sessionId?,cwd?,cursor?}`、`acp.remote.open {agentSessionId,cwd,title?,additionalDirectories?}`。
- `acp.prompt {text?,sessionId?,attachments?}`；或 `{text?,newSession:true,...创建字段}`。必须提供非空文本或至少一个附件；纯图片不会额外生成提示词。调用方完整控制提示词，立即返回 turnId；新会话与 sessionId 互斥。
- `acp.interaction.request {mode?,question,choices,allowCustom?,customLabel?}`：经 MCP 固定会话 binding 后提供给 Agent；`clarify`（默认）登记必要澄清，`followup` 登记两个可选后续问题。立即返回，本轮结束后由客户端创建可点击动作。延伸模式必须保留自定义输入，答案仍是 completed，不进入待回答状态。
- `acp.turn.status`、`acp.session.cancel`、`acp.session.steer {sessionId?,text}`。
- `acp.session.history {sessionId?,before?,limit?}`：分页消息，工具仅带摘要。完整详情改为按需读取，避免输出全文随历史和流式事件传输。
- `acp.message.details {sessionId?,messageId,before?,limit?}`：工具详情及终端输出分页（默认 16384、最多 65536 字符）。
- `acp.tools.catalog`：供 UI 明确选择的工具候选；排除 IME、internal 和 toolVisible=false 命令。
- `acp.permission.respond {requestId,optionId}` 或 `{requestId,outcome:"cancelled"}`。
- `acp.agent.authenticate {sessionId?,methodId}`、`acp.agent.logout`。
- `acp.agent.providers.list / set / disable`：按协商的 providers 扩展管理 API 端点。凭证只在显式调用中传输，不写入 session state。
- `acp.page.show / hide / ready`。

每个命令的输入、输出 Schema 都由 ACP 插件声明；宿主只验证和转发。page.ready 和设置 / 身份管理等内部命令不对模型开放。

## 动态 MCP 注入与排错

`tools` 非空时，ACP 插件向 MCP Gateway 请求仅包含这些命令的 stdio 启动配置，并在 `session/new`、`session/load` / `session/resume` 中传入 `mcpServers`。调用方无需往 Agent 的用户配置文件中永久注册服务器。空集合不注入 Overlay MCP；Gateway 仍在每次工具调用时检查命令允许列表。

Agent 支持 MCP 不等于系统策略允许启动某个服务器。Codex 还会读取机器级 `requirements.toml`，与 `CODEX_HOME` 相互独立。Windows 上该文件通常位于 `C:\ProgramData\OpenAI\Codex\requirements.toml`；如果其中设置了 MCP 允许列表，未列入的 `overlay` 会被禁用，即便会话注入的配置本身正确、`enabled = true`。

排查时分别验证 Gateway 的 `tools/list`、Codex 的实际运行状态以及一次真实工具调用。Codex 0.159.3 可通过 `mcp get overlay --json` 查看 `disabled_reason`，但必须向该诊断进程传入与会话相同的 MCP 配置：会话注入不会自动出现在另一 CLI 进程中。app-server 的 `mcpServerStatus/list` 需带 `threadId` 才能检查对应会话。codex-acp 2.1.1 的 `/mcp` 名单可能仅包含请求注册的服务器名，不能作为工具已加载的证据。

若确认是允许列表拦截，应由策略维护者备份原文件，仅补充指定服务器的实际程序身份，例如本机 Gateway 由 Node 启动时：

```toml
[mcp_servers.overlay.identity]
command = 'C:\Program Files\nodejs\node.exe'
```

程序路径须与 Gateway 返回的 `command` 完全一致。保留已有规则；不要删除整个允许列表、改用另一个 CODEX_HOME 来尝试绕过机器策略，或自动开放全部 Overlay 命令。策略生效后需要重新建立 Agent 连接，再验证工具调用；ACP 插件不会自行修改机器级策略。

## 性能与持久化

Ask 调用也会保留本地历史及 Agent 会话 ID；Agent 自身是否、如何保存远端历史由 Agent 决定。剪贴板 / 截屏新问答显式使用 `kind:"ask"`；直接 `acp.prompt` 新建后台会话且带结果交付时也默认归入 Ask。复用已有普通会话不会改变其分类。

默认问答预设通过 `delivery.followupChoices` 配置固定“详细解释”，结合 Agent 的两个延伸问题和一个“自定义”，在完整答案后显示四个链接；自定义也是继续提问入口。它们是可淘汰的便捷动作，不会阻止会话归档或缓存释放。模型未提供建议时仅显示固定选项与自定义。详情及工具参数示例见 [命令工作流](../../docs/acp-command-workflows.md)。

默认每 60 分钟整理一次：闲置 7 天或超过最近 100 个空闲 Ask 时自动归档；永久删除默认关闭。可分别设置归档天数、活跃数量、归档后的保留天数与归档数量；阈值 0 关闭该项限制。运行中、连接中、正在操作、待授权 / 待回答及当前选中会话受到保护，因此数量可暂时高于阈值。每批至多处理 50 条；归档可恢复，自动删除只清理本地索引、历史和重试附件，不触碰 Agent 远端历史或结果展示插件自己的标签页。

索引位于当前 Profile 的 `plugins/data/acp/sessions.sqlite`，使用 Node.js 24 的内置 `node:sqlite`；消息继续使用独立 JSONL 增量日志。启动、分页及整理只查索引，正文按访问加载；空闲缓存目标为 16 个，当前 / 运行 / 未保存会话不被淘汰，128 个繁忙缓存达到准入上限后明确拒绝新请求。空闲 Ask 连接在最近活动超过 60 秒后由每分钟维护释放，后续继续问答时重新 load / resume；待回答的交互不会被释放。重试附件位于 `retry/`，总量限制 128 MiB，不在每次请求时遍历全部历史文件。

首次升级事务迁移旧 `sessions.json`，成功提交后移除旧索引，保留原 JSONL。旧后台工作流会话（不含当前会话）推断为 Ask；其他保持普通分类，可在会话设置中纠正。旧会话消息数在未读取历史前可以为未知，不为统计而加载所有正文。

文本采用 40ms 合并增量、4096 UTF-16 字符格式化块、动态高度虚拟列表、分页历史、Markdown Worker、DOMPurify。已完成的历史块缓存格式化结果。思考和工具调用显示为无背景的紧凑过程行；按 turnId 分组，运行时显示过程，完成后自动折叠为一行摘要，只展开最终回答。中间的 assistant 说明也归入过程，点击摘要可重新展开，不删除历史。旧消息没有 turnId 时按用户消息分界兼容。思考正文默认折叠，工具详情属于独立抽屉，只在打开时请求。

终端输出独立积累，最终 terminal_exit 不覆盖先前输出。保留最近 1 Mi 字符，超限明确显示丢弃数量。详情页面默认只取 16 Ki 字符，旧输出可翻页。工具结构化文本 / diff 的单节预览有长度上限，避免一次渲染大量内容。跨 4096 字符分区的复杂 Markdown 表格 / 引用定义不保证完整排版语义。

每秒刷新追加日志，正文和终端输出分别保存增量；工具元数据 revision 变化即使显示文字不变也会保存。元数据写入 SQLite WAL 索引，不持久化连接或 busy 状态。异常退出后将运行中的 turn 标记为 interrupted，并分批恢复工作流；可能丢失最后一个尚未刷新窗口。恢复历史时跳过重复消息，但不丢弃 Agent 配置更新；显式导入远端会话时接收重放消息。

## 实现边界

- 当前客户端没有实现 / 宣告 `fs/read_text_file`、`fs/write_text_file` 和五个 client terminal RPC；这不禁用 Agent 自有的文件 / 命令工具。
- 未宣告 terminal authentication 与 elicitation（结构化表单 / URL 登录）能力。支持 Agent 自主管理的标准 authenticate 流程；需要终端交互的登录仍在 Agent CLI 完成。
- providers、fork、steering、subagents 等属于可选 / 扩展能力；按实际声明显示，不声称所有 Agent 都支持。子 Agent 支持状态展示，不冒充 AIR 等其他客户端使用其私有扩展。
- 未知配置类型显示未实现说明；原始能力声明可查看，不能用任意 JSON RPC 绕过选项检查。
- 修改设置不会自动开启网页搜索、扩大权限或增加工具暴露。

## 验证

```text
node tests/agent_tests.mjs
node tests/acp_capability_tests.mjs
node tests/acp_page_tests.mjs
node tests/acp_turn_view_tests.mjs
node tests/acp_ui_capability_tests.mjs
node tests/acp_session_library_tests.mjs
node tests/acp_session_ui_tests.mjs
```

浏览器测试使用 Playwright 与已安装的 Edge。新增用例包含 grouped / boolean / dependent config、旧协议回退、根目录 gating、终端输出与元数据恢复、远端列表 / 分支 / 导入、附件、身份、供应商和 steering，以及 360 / 760 / 1200 px 布局、编辑草稿保留、密钥遮蔽和按需详情。实装 Codex Adapter 2.1.1 已通过初始化、新会话、附加目录、完整配置列表和模式修改往返验证；未发送付费模型请求，不把这些检查当作供应商 web_search 可用性测试。

## 协议依据（2026-10-04）

- https://agentclientprotocol.com/protocol/v1/initialization
- https://agentclientprotocol.com/protocol/v1/session-config-options
- https://agentclientprotocol.com/protocol/v1/session-modes
- https://agentclientprotocol.com/protocol/v1/session-setup
- https://agentclientprotocol.com/protocol/v1/slash-commands
- https://agentclientprotocol.com/protocol/v1/tool-calls
- https://agentclientprotocol.com/protocol/v1/authentication
- https://agentclientprotocol.com/protocol/v1/file-system
- https://agentclientprotocol.com/protocol/v1/terminals
- https://agentclientprotocol.com/protocol/v1/elicitation
- https://developers.openai.com/codex/config-reference/

当前实现继续使用稳定 ACP v1；没有因为文档目录列出 v2 草案而迁移协议。
