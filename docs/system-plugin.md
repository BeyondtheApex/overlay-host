# 系统能力原生插件

Windows C++23 原生插件 `system`，通过宿主现有命令系统提供系统能力。当前实现静默截屏；无页面、常驻线程、轮询或额外运行时依赖。

## 直接截屏

命令：`system.screenshot`

```json
{"target":"cursor","maxImageDimension":2048}
```

- `target`：`cursor`（默认，鼠标所在显示器）、`primary`（主显示器）、`desktop`（所有显示器的虚拟桌面）、`foreground`（当前前台焦点窗口）。
- `foreground` 截取命令开始时前台窗口的桌面可见矩形，包含标题栏，去除不可见调整大小边框，并裁去屏幕外部分。不激活窗口；没有可见前台窗口时明确报错。遮挡在窗口上方的内容会出现在截图中，不尝试恢复被遮挡或屏幕外的内容。
- `maxImageDimension`：256–4096，默认 2048，等比缩小，不放大小图。
- 无选区界面、声音、焦点切换；不写系统剪贴板或剪贴板历史，不生成临时图片文件。系统保护的窗口遵循 Windows 截图限制，不绕过捕获保护；鼠标指针不包含在图片中。
- 使用物理像素坐标，支持负坐标和混合 DPI；虚拟桌面的显示器间隙也属于截图矩形。
- 返回 `attachments`、`bufferIds` 和 `metadata`。附件为真实 PNG 的宿主缓冲区引用，可原样作为 `acp.prompt.attachments`。metadata 包含捕获范围、时间戳（Unix 毫秒）、原始/输出尺寸、字节数和是否缩小。
- 截图最多 64 百万像素（64 × 1024 × 1024）、编码结果最多 8 MiB；错误直接返回，不改读之前的剪贴板。上传失败释放已经创建的缓冲区。

返回示意（ID、尺寸、时间以实际结果为准）：

```json
{"bufferIds":[42],"attachments":[{"kind":"image","name":"screenshot.png","mimeType":"image/png","bufferId":42,"consumeBuffer":true}],"metadata":{"source":"screen","target":"cursor","capturedAt":0,"x":0,"y":0,"sourceWidth":1920,"sourceHeight":1080,"width":1920,"height":1080,"hasImage":true,"resized":false,"bytes":12345}}
```

独立调用后，调用方需要把附件交给 ACP，或调用 `overlay.buffer.release {id:bufferId}` 释放；不要反复截屏后丢弃返回值。`consumeBuffer:true` 表示 **ACP 接收附件后**负责释放，并非截屏返回即释放。命令不默认导出为模型工具，因为返回的是交接用缓冲区引用；获取材料应由问答入口完成。

## 一键询问 AI

`clipboard-actions` 仅提供可编辑的快捷键预设，不注册跨插件的问答包装命令：

- **Ctrl+Alt+S**：`system.screenshot` → `acp.session.create` → `acp.prompt`。
- **Ctrl+Alt+W**：同一命令链，第一步固定 `target:"foreground"`。
- **Ctrl+Alt+A**：第一步换成 `overlay.clipboard.export`，省略 id 读取最近历史项目。
- 快捷键 ID 分别为 `clipboard-actions.ask-screen/window/latest`，可以在宿主设置中修改，用户覆盖优先。
- 屏幕入口默认鼠标所在显示器；配置中的 `screenTarget` 可选主屏幕、全部屏幕或前台窗口。窗口快捷键始终固定窗口范围。
- 三个预设共享提示词、图片尺寸、工具名单、会话和交付/续问模板。新会话为默认策略；当前/固定会话使用相应 ACP 原子命令。

组合中的 `saveAs` / `$result` 传递图片附件与会话 ID；`$literal` 保护传给 ACP 的交付模板。源步骤成功后登记 `onError` 缓冲区释放，ACP 接收前失败或取消时执行，接收成功后由 ACP 释放。完整注册示例见 [ACP 命令组合](acp-command-workflows.md)。

截图命令仅依赖自己的原生插件。快捷键组合需要相应原子命令可用；预设插件本身无需依赖目标插件启动。没有 `clipboard-actions.ask.screen` 这样的组合包装命令，需要从命令入口执行整条组合时使用现有 `overlay.command.sequence.run` 或 `overlay.hotkey.run`。

## 构建与验证

标准 Windows 构建自动生成 `build/system/system.dll` 和 `plugin.json`，由 `bundled-plugins.json` 发现。宿主构建依赖 `overlay_system_plugin`。

```powershell
cmake --build build --target overlay_system_plugin_tests overlay_agent_assets --parallel 4
.\build\overlay_system_plugin_tests.exe
node tests/system_actions_tests.mjs build/overlay_system_plugin_tests.exe
node tests/clipboard_actions_tests.mjs
node tests/acp_delivery_tests.mjs
```

原生测试短暂显示一个不抢焦点的测试窗口，验证真实像素、前台窗口裁剪范围、PNG 解码、尺寸、缓冲区分块及失败清理、资源释放、剪贴板/焦点保持和卸载重载，需要可交互桌面且有一个可见的前台应用。以上两个截屏测试仅在 `OVERLAY_TEST_REAL_HOST=ON` 时加入 CTest。链路测试运行隔离的原生控制端口及本地 ACP 协议测试 Agent，不使用真实模型或修改用户 ACP 配置；它验证屏幕/窗口图片传输与交付，不代表模型理解质量。
