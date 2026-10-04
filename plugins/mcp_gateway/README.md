# Overlay MCP Gateway

独立 stdio MCP 服务；不依赖 ACP 是否启用。宿主运行后，外部 MCP 客户端可以配置：

```json
{
  "command": "node",
  "args": ["G:/ai/build/mcp_gateway/server.mjs", "--port", "43127", "--tools", "overlay.view.move,overlay.view.update,overlay.focus.set"]
}
```

默认工具集合为空。只提供调用方明确选择的命令；输入法命令和 `mcp.gateway.*` 管理命令不会作为工具暴露。不允许 Agent 在工具参数中自行扩大选择范围。

过滤依据注册时的 `inputMethod`、`userAction`、`toolVisible` 元数据，MCP 不按名字判断插件类别。所选范围随组合命令、延时任务及脚本异步 `host.call` 传递，下游目标也必须在范围内。插件如果把工作委托给其它命令，调用方的集合需要包含这些目标。原生/Node 插件本身是受信任代码，命令范围不是操作系统沙箱。

命令使用 JSON Schema Draft 7，契约由命令的实现方在注册时携带：宿主模块声明自己的命令，插件声明自己的命令。通用注册器只负责存储、编译和校验，不按命令名猜测或补充 Schema，也不维护插件命令表。MCP 从 list/describe 读取这些已注册的定义并转换，不另存一套业务字段。

仓库内非输入法命令显式提供输入 Schema。旧版第三方插件未声明 Schema 时仅保留 ABI 兼容：布尔参数标志对应 boolean，其余使用无约束的 `{}`；这不代表该命令具备精确的字段契约。调用时校验输入和成功输出，复杂参数直接作为结构化 arguments 传递，不要求 Agent 在字符串内拼 JSON。

协议支持 initialize、ping、tools/list、tools/call，协商 2024-11-05 / 2025-03-26 / 2025-06-18。请求使用 UUID，避免宿主幂等键跨进程冲突。宿主响应 ID 回传；也兼容旧宿主按 socket 顺序响应。连接关闭和 10 秒超时会结束等待，stdin 关闭会断开宿主连接。

outputSchema 未提供时省略；数组、标量结果包在 `{value:...}` 的 structuredContent 中，对应输出 Schema 同步包装。

多媒体命令可在自己的对象输出 Schema 上声明 `"x-overlay-content": true`，返回 `{content:[...], metadata:{...}}`。`content` 支持真实 text / image / audio 内容块；图片和音频使用 `data`（base64）及 `mimeType`。Gateway 将它们直接转为 MCP content，并在第一个 text 块中提供 metadata；不会把媒体字节重复拼进文本 JSON。这类工具省略 MCP 的 outputSchema / structuredContent，宿主仍按命令所有者的完整输出 Schema 校验：部分客户端（已验证 Codex 0.159.3）优先使用 structuredContent 替代所有 content，如果只放 metadata，会同时丢失图片、音频和完整文本。只有命令所有者明确声明该约定才会转换，普通业务字段名为 content 的 JSON 不会被误判。每次返回最多 32 个块、16 MiB 编码内容。

剪贴板联动应使用 `overlay.clipboard.list {limit:1}` 找到最近 ID，然后调用 `overlay.clipboard.read {id}` 获取完整文本及可供模型观看的 PNG。`list.textData` 只是预览或 `[Image]` 占位符；旧 `get` 保留原始 Windows 格式用于编辑、恢复，不能代替多模态读取。原生宿主负责 PNG/DIB/DIBV5/Bitmap 解码和大小限制，Gateway 只按声明转换，不包含剪贴板命令名特判。默认图像最长边 2048，可通过 `maxImageDimension` 选择 256–4096；metadata 报告尺寸、缩放与不支持格式，解码失败不会伪装成已读图。

ACP 的图片附件与 MCP 工具返回图片是两条独立通道：前者使用 `acp.prompt.attachments` 并检查 Agent 的 `promptCapabilities.image`；后者由 Agent 的 MCP 客户端把 image 内容块交给模型。两者最终仍要求所选模型/供应商支持图像，不能从 ACP 协商能力推断供应商一定支持。

输入 Schema 本身不是 `type:object` 时（包括 Markdown 的字符串/对象联合类型），MCP 将其放在必填的 `value` 字段中，保留完整原 Schema。例如 `markdown-container.show` 的 MCP arguments 为 `{ "value": { "markdown": "# Hello" } }`，也可用 `{ "value": "# Hello" }`。宿主原有调用形式不变。布尔值不会被字符串强制转换，错误类型仍由宿主校验拒绝。

包装会同步修正本地 `$ref` 指针，保留独立 `$id` 资源。`const`、`default`、`enum` 等关键字中的业务数据原样保留。成功结果只有在声明 outputSchema 时才按相同规则承诺其输出形状。

插件命令：

- `mcp.gateway.tools.list {tools:[]}`：发现并转换所选命令。
- `mcp.gateway.server.config {tools:[],port?}`：给 ACP 等调用方返回带真实路径的 stdio Server 配置。
- `mcp.gateway.status {}`：查询协议、传输和安装路径。没有伪装成已启动服务的 ready 状态。

验证包括模拟旧宿主协议和真实 ControlServer 的工具发现、参数校验、调用、跨客户端请求 ID。运行 `ctest --test-dir build --output-on-failure`。
