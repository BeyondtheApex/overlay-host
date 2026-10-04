# 可组合的 ACP 问答与展示（2026-10-04）

## 职责

| 部件 | 负责 | 不负责 |
|---|---|---|
| 宿主命令序列 | 既有命令执行、类型化参数绑定、Schema 校验、权限交集、异步 operation | 剪贴板问答提示词、Agent 业务策略 |
| `command-templates` | 保存复用序列、持久化动作与表单、软件内链接、一次性提交 | Agent 协议、读取剪贴板、渲染 Markdown |
| `acp` | `acp.prompt`、会话与轮次、标准多模态输入、结果交付、澄清与续问绑定 | 猜来源、内置解题提示词、硬编码 Markdown 命令 |
| `mcp-gateway` | 按命令所有者 Schema 导出显式选中的工具，隐藏不可改写的绑定字段 | 默认暴露全部命令、维护插件命令 Schema 表 |
| `clipboard-actions` | 读取历史中的指定/最近项目、调用方提示词与会话策略、默认展示模板、快捷键 | 另一套 ACP 会话/任务调度器 |
| `markdown-container` | Markdown 展示、通用动作表单、软件内链接、代码复制 | 决定如何问 AI、拼接模型提示词 |

保留 `acp.prompt`。没有新增 `acp.ask`、`acp.quickask.clipboard` 或第二套任务层。选中内容、网页提取等以后只需各自获取材料，再调用同一接口。

## 用户入口

- 默认 **Ctrl+Alt+A**：询问软件剪贴板历史的最近项目，独立新会话，保持当前 ACP 会话和面板状态。
- 快捷键由宿主管理，ID `clipboard-actions.ask-latest`；可在宿主快捷键设置修改。用户已有覆盖优先。
- 插件「剪贴板问答」设置页可编辑提示词、会话策略（新/当前/固定）、工具白名单、图像最大尺寸、展示及续问模板。
- `clipboard-actions.ask.latest {text?}` / `clipboard-actions.ask.item {id,text?}`；省略 text 使用调用方保存的提示词。
- `clipboard-actions.status` 查询最近提交和对应 ACP 轮次；`acp.turn.status {sessionId}` 分别报告模型状态与交付状态。
- 默认推断明确意图：题目直接解答，编程题给完整代码。仅实质歧义时才澄清。这是可编辑的调用方策略，不能保证任何模型永远做出正确判断。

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
        "markdown":{"$input":"text"},
        "status":{"$input":"status"},
        "error":{"$input":"error"},
        "interaction":{"$input":"interaction"},
        "autoScroll":false,"activate":true
      }},
      {"command":"markdown-container.show","args":{}}
    ],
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

交付输入：`sessionId`、`turnId`、`text`（最后一段 assistant 回复）、`status`（completed/waiting/error/cancelled 等）、`error`、`interaction`（无澄清时 null）、`controls`（取消或重试等通用动作组）、`context`。`steps` 在一轮结束时运行；可选 `statusSteps` 接受 running/permission 等小型状态更新。默认模板在容器中提供取消、失败重试与授权选项；完成的答案下方还提供“继续提问”，沿用同一会话和展示位置。没有每 token 展示命令，也不依赖 ACP 页面打开。

`replySteps` 是调用方写的已有命令序列。ACP 固定本轮 sessionId/turnId/context，点击时容器只提交声明过的 `form` 字段。`expectedTurnId` 是推荐的续问保护：新轮次开始后旧链接不能再给同一会话重复提问。

配置 `replySteps` 即明确启用本会话的 `acp.interaction.request` 工具。它经 MCP 注入，binding 参数由宿主固定并从模型可见 Schema 中移除；Agent 不能选择另一会话/目标。其余工具仅由 tools 白名单选择。依赖 Agent 支持 ACP MCP 服务器注入；不支持时有连接错误，不假称其具有工具能力。

## 模板沿用原有指令语法

`overlay.command.sequence.run` 仍执行 `steps:[{command,args,saveAs?,repeat?}]`，新增：

- `inputs`：本次执行输入。
- `{"$input":"source.items.0.text"}`：对象路径与数组下标，保留实际 JSON 类型。
- `{"$result":"previous.items.0.id"}`：前面 saveAs 结果，也支持数组下标。
- `{"$literal":...}`：不解释内层模板。把 delivery 或另一个模板作为步骤参数时，使用它保护其中的 `$input`。
- 从引用取到的数据不再递归解析，文本里包含 `$input` 不会成为命令。
- `allowedCommands` 只收窄现有调用权限，不能放宽。保存的模板/动作保留原调用权限，跨重启有效。

`command-templates.save/get/list/run/delete` 提供命名模板；没有新的脚本语言或 eval。目标命令参数在绑定后再由目标所有者 Schema 校验。

## 软件内链接与表单

`command-templates.action.create` 注册 `{question,choices,steps,context?,expiresInMs?}`；返回公开 descriptor。`choices` 含 label、固定 values、可选 fields。字段支持 string/number/boolean、required、长度/范围限制。

链接为 `overlay-action://<随机动作 UUID>/<选择编号>`。其中没有可执行 JSON、命令、提示词或会话私密配置。普通选项单击提交；有字段的选项展开表单。渲染器调用 action.resolve 后展示，action.submit 验证字段、原子锁定该组，再运行保存的序列。

默认澄清给最多三个固定选项和一个自定义输入；ACP 工具也允许调用方需要的其他数量。别的容器可以复用同一 descriptor/API，不必知道 ACP。

动作默认有效七天，最多保留 256 组，单一定义最多 256 KiB。容量满时优先清理终态及标记 transient 的便捷入口；不会因积累大量已完成答案的“继续提问”入口而阻塞新请求。双击不会执行两次；失效、撤销、字段错误、执行失败均显示。重启保留未提交的动作；在提交中突然退出的动作标记 interrupted，**不会自动重放有副作用的命令**。

## 多模态与缓冲区

`overlay.clipboard.export {id?,maxImageDimension?}` 读取历史数据库，返回真实文本/PNG 的 `attachments` 缓冲引用和 `metadata`；省略 id 取最新条目。不读列表占位符，不修改系统剪贴板。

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

当前实机验证包含：历史图片 128 → Codex ACP / 已配置模型 → 完整中序遍历解答和代码；历史文本 → 一句话结果（无工具调用）；点击自定义选项 → 同会话更新原容器；保留一个待选问题并重启宿主 → 选择固定选项继续成功。ACP 面板全程隐藏。模型的解题质量及是否恰当澄清仍由模型与调用方提示词共同决定，不宣称协议能够保证其理解永远正确。
