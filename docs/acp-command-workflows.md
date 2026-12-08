# 可组合的 ACP 问答与展示（2026-10-06）

## 职责

| 部件 | 负责 | 不负责 |
|---|---|---|
| 宿主命令序列 | 既有命令执行、类型化参数绑定、Schema 校验、权限交集、异步 operation | 剪贴板问答提示词、Agent 业务策略 |
| `command-templates` | 保存复用序列、持久化动作与表单、软件内链接、一次性提交 | Agent 协议、读取剪贴板、渲染 Markdown |
| `acp` | `acp.prompt`、会话与轮次、标准多模态输入、结果交付、澄清与续问绑定 | 猜来源、内置解题提示词、硬编码 Markdown 命令 |
| `mcp-gateway` | 按命令所有者 Schema 导出显式选中的工具，隐藏不可改写的绑定字段 | 默认暴露全部命令、维护插件命令 Schema 表 |
| `clipboard-actions` | 保存提示词、会话和展示配置，注册由原子命令组成的默认快捷键 | 读取材料、调用 ACP 的包装命令或私有任务状态 |
| `system` | 原生静默截屏，返回标准 PNG 附件与捕获元数据 | ACP 会话、问答提示词、系统剪贴板历史 |
| `markdown-container` | Markdown 展示、通用动作表单、软件内链接、代码复制 | 决定如何问 AI、拼接模型提示词 |

保留 `acp.prompt`。没有新增 `acp.ask`、`acp.quickask.clipboard` 或第二套任务层。选中内容、网页提取等以后只需各自获取材料，再调用同一接口。

## Ask 会话管理

后台 Ask 同样保存会话和历史。新问答预设显式传入 `kind:"ask"`，在 ACP 的「Ask」列表查看，与普通会话及 Ask 归档分开分页；已有固定 / 当前会话保持原分类。默认每小时归档闲置 7 天或超过最近 100 个的空闲 Ask，永久删除默认关闭。可在「设置 → Ask 管理」调整开关、时间及数量阈值，手工归档 / 恢复；自动整理保护运行、待授权 / 待回答、正在操作和当前选中的会话。

策略与命令见 [ACP 插件](../plugins/acp/README.md)。列表基于 SQLite 索引，每页最多 100 条，历史按需读取、空闲缓存有上限；整理每批最多 50 条。归档及自动删除只处理本地会话，不删除 Agent 自己的远端历史，也不关闭展示插件的标签页。旧带交付工作流的非当前会话迁移为 Ask，可在会话设置中纠正分类。

## 用户入口与命令归属

快捷键系统已支持 `steps`、`saveAs`、`$result`；业务组合直接注册为步骤，不再增加 `clipboard-actions.ask.*` 或 `clipboard-actions.status` 命令。

| 默认快捷键 | 快捷键 ID（不是命令） | 第一步 |
|---|---|---|
| Ctrl+Alt+A | `clipboard-actions.ask-latest` | `overlay.clipboard.export {}` |
| Ctrl+Alt+S | `clipboard-actions.ask-screen` | `system.screenshot {target:"cursor"}` |
| Ctrl+Alt+W | `clipboard-actions.ask-window` | `system.screenshot {target:"foreground"}` |

- `overlay.clipboard.export` 由宿主剪贴板模块提供，省略 `id` 就取历史中最新保留的一项；显式 `id` 读取指定项目。
- `system.screenshot` 由 `system` 原生插件提供。窗口快捷键固定 `foreground`，屏幕快捷键采用保存的 `screenTarget`。
- `acp.session.create/current.get/configure`、`acp.prompt` 由 ACP 提供；Markdown 展示命令由 `markdown-container` 提供。
- `clipboard-actions` 只注册 `config.get/set` 两个自己的配置命令，通过 `overlay.hotkey.default.register` 提交默认组合；配置页按钮直接调用 `overlay.command.sequence.run`。没有目标插件的加载依赖，缺少原子命令时宿主将对应快捷键标记为不可用。
- 默认注册只要求快捷键 ID 属于调用插件，不要求步骤命令归属相同。卸载预设插件移除其默认绑定；用户键位覆盖仍优先。受限命令调用不能注册以后由全局键盘执行的默认绑定。
- 最近请求查询复用 `overlay.operation.list/query` 和 `acp.turn.status`；取消、重试和重新交付直接调用所属提供者。

例如“获取第一个剪贴板内容并提问”的注册结构如下；实际提示词、工具名单和展示模板来自保存的配置（实现见 `plugins/clipboard_actions/presets.mjs`）：

```json
{
  "id":"clipboard-actions.ask-latest",
  "key":65,"modifiers":6,"context":"global","mode":"press",
  "steps":[
    {"command":"overlay.clipboard.export","args":{},"saveAs":"source",
     "onError":[{"command":"overlay.buffer.release","args":{"ids":{"$result":"source.bufferIds"},"ignoreMissing":true}}]},
    {"command":"acp.session.create","args":{"kind":"ask","makeCurrent":false,"title":"剪贴板问答","tools":[]},"saveAs":"session"},
    {"command":"acp.prompt","saveAs":"answer","args":{
      "sessionId":{"$result":"session.sessionId"},
      "text":"请解释随附内容",
      "attachments":{"$result":"source.attachments"},
      "delivery":{
        "context":{"tabId":{"$result":"session.sessionId"},"title":"剪贴板问答"},
        "steps":{"$literal":[
          {"command":"markdown-container.tab.update","args":{"tabId":{"$input":"context.tabId"},"title":{"$input":"context.title"},"markdown":{"$input":"text"}}},
          {"command":"markdown-container.show","args":{}}
        ]}
      }
    }}
  ]
}
```

新会话是默认策略，`makeCurrent:false` 保持当前 ACP 会话和面板状态；当前会话模式先 `current.get` 再 `configure`，固定会话模式直接 `configure`，最后均调用同一个 `acp.prompt`。提示词、会话策略、工具名单、尺寸和展示/续问模板在设置页编辑，页面也显示完整默认命令链。用户自定义的快捷键步骤优先于默认预设。

默认提示词对题目直接解答、编程题给出代码，仅实质歧义时澄清；这是调用方可编辑的策略，不保证任何模型永远判断正确。

## 通用 ACP 输入

```json
{
  "newSession": true,
  "makeCurrent": false,
  "text": "调用方决定如何处理材料",
  "attachments": [
    {"kind":"text","name":"材料","text":"实际内容","asPrompt":true},
    {"kind":"image","name":"截图.png","mimeType":"image/png","bufferId":42,"consumeBuffer":true}
  ],
  "tools": [],
  "delivery": {
    "context": {"tabId":"my-result","title":"结果"},
    "steps": [
      {"command":"markdown-container.tab.update","args":{
        "tabId":{"$input":"context.tabId"},
        "title":{"$input":"context.title"},
        "blockId":{"$input":"turnId"},
        "markdown":{"$input":"text"},
        "status":{"$input":"status"},
        "error":{"$input":"error"},
        "interaction":{"$input":"interaction"},
        "controls":{"$input":"controls"},
        "activate":true
      }},
      {"command":"markdown-container.show","args":{}}
    ],
    "followupChoices":[{"label":"详细解释","response":"请结合上文材料详细解释刚才的答案。"}],
    "replySteps": [
      {"command":"acp.prompt","args":{
        "sessionId":{"$input":"sessionId"},
        "expectedTurnId":{"$input":"turnId"},
        "text":{"$input":"form.response"}
      }}
    ]
  }
}
```

以上直接作为 `acp.prompt` 的参数。既有会话使用 `sessionId`，不同时传 `newSession:true`。`delivery` 保存于会话，续问省略时沿用；可以在下一轮显式替换。

交付输入：`sessionId`、`turnId`、`text`（最后一段 assistant 回复）、`status`（completed/waiting/error/cancelled 等）、`error`、`interaction`（无澄清时 null）、`controls`（取消、重试、可选续问等通用动作组）、`context`。`steps` 在一轮结束时运行；可选 `statusSteps` 接受 running/permission 等小型状态更新。默认模板在容器中提供取消、失败重试与授权选项；完成的答案下方提供延伸选项，“自定义”同时承担继续提问，沿用同一会话和展示位置。没有每 token 展示命令，也不依赖 ACP 页面打开。

`replySteps` 是调用方写的已有命令序列。ACP 固定本轮 sessionId/turnId/context，点击时容器只提交声明过的 `form` 字段。`expectedTurnId` 是推荐的续问保护：新轮次开始后旧链接不能再给同一会话重复提问。

默认交付模板不传 `autoScroll`：新结果标签采用 Markdown 容器默认开启的自动滚动；后续状态与答案更新保留用户的暂停/恢复、速度和停顿设置。问答预设不应在每次交付时强制关闭或开启滚动。

默认模板将 `turnId` 绑定到容器通用的 `blockId`：新轮次追加 Markdown 块，同一轮的状态更新、结果交付或重试只更新该块。续问不会清空旧答案，重新交付不会重复追加。容器不识别 ACP 或会话，只按调用方给出的块 ID 更新；省略 `blockId` 仍是替换整篇文档。只有当前轮的状态和操作控件保留在容器中，历史回答作为独立 Markdown 块持久化。

配置 `replySteps` 即明确启用本会话的 `acp.interaction.request` 工具。它经 MCP 注入，binding 参数由宿主固定并从模型可见 Schema 中移除；Agent 不能选择另一会话/目标。其余工具仅由 tools 白名单选择。依赖 Agent 支持 ACP MCP 服务器注入；不支持时有连接错误，不假称其具有工具能力。

### 澄清与回答后的延伸

`acp.interaction.request` 是本插件通过 MCP 暴露的工具，不是阻塞式的 ACP 用户输入 RPC。它登记本轮的结构化选项并立即返回；Agent 结束本轮后，插件创建 `command-templates` 动作组并交给结果容器显示。点击链接只提交选项编号或自定义文字，由已保存的 `replySteps` 启动同一会话的新轮次。

- `mode:"clarify"`（省略时的旧行为）：确有实质歧义才提问；默认提示词要求最多三个选择加自定义。通过 `interaction` 显示，交付状态为 `waiting`，待回答期间受 Ask 整理保护。
- `mode:"followup"`：意图明确时提供恰好两个 AI 预测的后续问题，并保持自定义入口；每个选择包含短 `label` 和完整 `response`。工具立即返回后 Agent 仍须输出完整最终答案。通过 `controls` 显示，状态保持 `completed`，不设置待回答标记，也不阻止空闲释放或归档。
- 默认 Ask 的 `delivery.followupChoices` 提供固定“详细解释”；客户端合并两个 AI 问题和一个“自定义”，共四项，不再单列“继续提问”。固定选项的文字与提示词属于调用方可编辑模板，ACP 只做结构化组合。通用模板最多提供三个固定选项；澄清不会混入固定延伸选项。
- 如果 Agent 未调用 followup 工具，仅显示可执行的固定选项和自定义，不伪造 AI 预测问题，不额外发送一次模型请求。提示词是行为引导，不能保证所有模型都遵循。

```json
{
  "mode":"followup",
  "question":"继续探索",
  "choices":[
    {"label":"有什么边界情况？","response":"请结合原题解释容易忽略的边界情况。"},
    {"label":"能换一种解法吗？","response":"请给出另一种解法并比较复杂度。"}
  ],
  "allowCustom":true
}
```

设置入口为管理窗口 `Runtime → clipboard-actions → Settings`。未修改过的上一版默认提示词和交付模板在加载时自动升级；自定义内容不覆盖，需要时点击“恢复默认提示词和 Markdown 模板”，检查后保存。已经创建的旧会话继续沿用自身保存的交付配置，新 Ask 使用更新后的预设。

交付模板迁移按对象内容比较，忽略 JSON 对象字段顺序，保留数组顺序及实际值的差异；宿主重排字段不会再使旧默认模板漏升级。提示词与交付模板独立迁移，因此提示词已更新时，缺少“详细解释”的旧默认模板仍会补齐。固定“详细解释”由调用方配置提供，不依赖模型生成预测问题。

## 模板沿用原有指令语法

`overlay.command.sequence.run` 执行 `steps:[{command,args,saveAs?,repeat?,onError?}]`：

- `inputs`：本次执行输入。
- `{"$input":"source.items.0.text"}`：对象路径与数组下标，保留实际 JSON 类型。
- `{"$result":"previous.items.0.id"}`：前面 saveAs 结果，也支持数组下标。
- `{"$literal":...}`：不解释内层模板。把 delivery 或另一个模板作为步骤参数时，使用它保护其中的 `$input`。
- 从引用取到的数据不再递归解析，文本里包含 `$input` 不会成为命令。
- `allowedCommands` 只收窄现有调用权限，不能放宽。保存的模板/动作保留原调用权限，跨重启有效。

`onError:[{command,args}]` 在所属步骤成功后登记，参数当场绑定到该次结果。后续失败或取消时按成功步骤的逆序执行清理组，组内保持声明顺序；成功结束则丢弃。清理仍受原始权限范围约束，不继承取消 token；清理错误写入 operation 结果的 `cleanupErrors`，保留原错误。已经开始的同步步骤先收集结果再响应取消，避免丢失刚分配的资源。这是显式补偿，不是事务回滚；进程崩溃不保证执行。序列启动前检查直接步骤和清理命令是否存在，执行时仍验证参数和权限。

`command-templates.save/get/list/run/delete` 提供命名模板；没有新的脚本语言或 eval。目标命令参数在绑定后再由目标所有者 Schema 校验。

## 软件内链接与表单

`command-templates.action.create` 注册 `{question,choices,steps,context?,expiresInMs?}`；返回公开 descriptor。`choices` 含 label、固定 values、可选 fields。字段支持 string/number/boolean、required、长度/范围限制。

链接为 `overlay-action://<随机动作 UUID>/<选择编号>`。其中没有可执行 JSON、命令、提示词或会话私密配置。普通选项单击提交；有字段的选项展开表单。渲染器调用 action.resolve 后展示，action.submit 验证字段、原子锁定该组，再运行保存的序列。

默认澄清给最多三个固定选项和一个自定义输入；ACP 工具也允许调用方需要的其他数量。别的容器可以复用同一 descriptor/API，不必知道 ACP。

动作默认有效七天，最多保留 256 组，单一定义最多 256 KiB。容量满时优先清理终态及标记 transient 的便捷入口；回答后的延伸选项属于 transient，不会因积累大量已完成答案的入口而阻塞新请求。双击不会执行两次；失效、撤销、字段错误、执行失败均显示。重启保留未提交的动作；在提交中突然退出的动作标记 interrupted，**不会自动重放有副作用的命令**。

## 多模态与缓冲区

`overlay.clipboard.export {id?,maxImageDimension?}` 读取历史数据库，返回真实文本/PNG 的 `attachments` 缓冲引用、`bufferIds` 和 `metadata`；省略 id 取最新条目。不读列表占位符，不修改系统剪贴板。

`system.screenshot {target?,maxImageDimension?}` 是独立原生命令，直接捕获屏幕并返回同形状的 `attachments` / `bufferIds` / `metadata`；可交给通用 `acp.prompt`。无需修改 ACP。物理像素/DPI、PNG 编码、图像限额和上传失败清理由原生插件负责，组合中的 `onError` 使用 `overlay.buffer.release {ids,ignoreMissing:true}` 负责 ACP 接收前失败或取消时的释放。详见 [系统能力插件](system-plugin.md)。

通用大附件：先 `overlay.buffer.create` 上传第一段，再使用 `overlay.buffer.append {id,expectedSize,base64}` 上传后续段，每段最多 256 KiB。expectedSize 防止重复/错序追加。读者用 generation 检测内容变更。最后将 bufferId 交给 ACP。调用方中途放弃需 `overlay.buffer.release`。

ACP 每次读取 256 KiB，材料上限 12 MiB。`consumeBuffer:true` 将释放职责移交 ACP；复制失败也释放。Agent 收到标准 ACP text/image/audio/resource 内容，不是文件名、base64 文本说明或 `[Image]`。

接受后把当轮输入快照保存到当前 profile；失败/中断可 `acp.turn.retry`，不重新读取“此刻”的剪贴板。成功后移除快照；每个会话只保留最新失败输入，总快照上限 128 MiB。插件/软件在异步接受与快照完成之间退出时，可能没有可重试快照，命令会明确报错。

## 错误与性能

- 模型完成与展示完成分开：turn.status、turn.deliveryStatus、turn.deliveryError。目标失败时 `acp.delivery.retry` 只重送已完成结果，不再次调用模型。
- 隐藏 ACP 时的授权请求也能通过 statusSteps 给目标交互表单；只提交 Agent 广告的选项，不自动批准。
- 容器只把活动 tab 的正文发给内容页，工具栏只有标题；状态变动不重新解析不变的 Markdown。更新保留当前位置/选择，正文保存防抖 250ms，关闭时刷新。
- 单轮最终结果一次交付，不把思考/工具详情反复格式化进结果容器。ACP 本身原有分块虚拟化保持不变。
- 单次很长的最终 Markdown 仍由 Markdown 渲染器解析一次；这里没有宣称对任意大小的单文档实现了完整虚拟化。

验证入口：`tests/acp_delivery_tests.mjs`、`tests/clipboard_actions_tests.mjs`、`tests/markdown_actions_page_tests.mjs`、`overlay_core_tests`、`overlay_clipboard_content_tests`；已有 ACP/MCP/Markdown 回归继续运行。

此前包装入口的实机模型验证包含：历史图片 128 → Codex ACP / 已配置模型 → 完整中序遍历解答和代码；历史文本 → 一句话结果（无工具调用）；点击自定义选项 → 同会话更新原容器；保留一个待选问题并重启宿主 → 选择固定选项继续成功。ACP 面板全程隐藏。模型的解题质量及是否恰当澄清仍由模型与调用方提示词共同决定，不宣称协议能够保证其理解永远正确。

2026-10-06 组合版本通过真实宿主序列执行器、真实原生截屏/隔离剪贴板数据库、真实脚本插件 runner 与本地 ACP 协议测试 Agent 验证：三个快捷键、PNG/文本传输、结果交付、同会话续问、失败清理和无包装命令。该验证不调用真实模型。
