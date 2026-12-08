# 插件命令契约与生命周期

## 职责

| 模块 | 负责的内容 |
| --- | --- |
| 宿主功能模块 | 注册自己的命令、输入 Schema、实际处理函数；管理窗口、Page、View、焦点、资源和主线程 |
| 原生/脚本插件 | 注册自己的命令及输入/输出 Schema；在 manifest 中声明运行策略与依赖 |
| 通用命令注册器 | 验证 Draft 7 Schema、确认注册结果、发现命令、验证调用输入和声明了契约的成功输出 |
| 插件目录 | 持久化安装与启用状态，恢复内置/用户插件，解析依赖，管理启停与失败恢复 |
| MCP Gateway | 从运行时注册表发现所选命令，转换 MCP 参数/结果形状，携带调用范围 |
| ACP | 管理 Agent 进程、会话、当前会话、权限请求、流式内容和交互页面 |

宿主没有按插件命令名补业务 Schema 的表。`plugins/bundled-plugins.json` 仅列出产品随附包的相对路径；ID、版本、入口和策略从各包自己的 `plugin.json` 读取。

## 命令注册

脚本插件：

```js
const token = overlay.commands.register('example.resize', 'Resize the plugin View', handler, {
  inputSchema: {
    type: 'object',
    required: ['width', 'height'],
    properties: {
      width: {type: 'integer', minimum: 1, maximum: 8192, description: 'Viewport width in pixels.'},
      height: {type: 'integer', minimum: 1, maximum: 8192, description: 'Viewport height in pixels.'},
    },
    additionalProperties: false,
  },
  outputSchema: {type: 'boolean', description: 'Whether the resize was applied.'},
  userAction: true,
  toolVisible: true,
  inputMethod: false,
  category: 'view',
});
await overlay.commands.whenRegistered(token);
```

`register()` 保持同步返回 token；runner 在宣布 ready 前等待所有注册 ACK。无效 Schema、重复命令或初始化异常会让激活失败并回滚。运行中发生注册失败或协议错误时，实例进入 failed 状态、撤销注册并终止其进程树，可通过普通目录命令重新启动。

原生插件通过 `ovl_command_description` 的 `input_schema_json` / `output_schema_json` 声明相同契约；新增尾部字段按 `size` 检测，保持旧 ABI 兼容。`purpose` 位支持 `OVL_COMMAND_INTERNAL`、`OVL_COMMAND_NO_TOOL`、`OVL_COMMAND_INPUT_METHOD`，`category` 声明分类。错误注册返回实际诊断。

内部页面 ready 命令设置 `userAction:false, toolVisible:false`。输入法通过 `inputMethod` 或插件 manifest 声明；MCP 不根据名称前缀或 owner 子字符串猜测。

无参对象明确使用 `additionalProperties:false`。事件 payload、目标命令 arguments、Agent 扩展内容等动态数据保持开放，并说明由谁解释；不能用伪造的固定字段覆盖它们。旧第三方插件缺 Schema 时仍有通用 ABI 兼容，但不计入完整契约覆盖。

## 运行策略与目录

### View 边缘工具栏

插件仍负责工具栏 Page、按钮和交互。需要固定高度时，将工具栏 View 绑定到正文节点的直接子节点，再调用：

```js
await overlay.host.call('overlay.scene.view.overlay', {
  view: toolbarView, parent: contentView,
  layout: {edge: 'top', height: 52, gap: 0},
});
```

宿主在通用场景快照中解析位置、宽度、旋转和输出；高度独立于父 View 的缩放，CEF 视口随宽度重新排版。渲染、拾取与 `overlay.scene.query` 使用同一几何结果。`edge` 支持 `top` / `bottom`，高度和间距以场景单位表示（标准桌面相机下等于像素）。省略 `layout` 或传 `null` 保持普通子节点变换规则；不改变其他浮层、IME 或 View Editor 的布局。宿主不包含 Markdown、网页按钮或轮询逻辑。

```json
{
  "id": "example",
  "version": "1.0.0",
  "kind": "script",
  "entry": "plugin.mjs",
  "runtime": {
    "role": "plugin",
    "userTransform": true,
    "userStop": true,
    "inputMethod": false
  },
  "dependencies": [],
  "optionalDependencies": []
}
```

`role` 为 `plugin` 或 `shell`。宿主依据策略决定运行清单分类和用户操作能力，不判断 workspace-manager 等具体包名。workspace-manager 自己声明 shell 角色及其窗口布局策略。

需要在无可见页面时继续提供功能的插件，在自己的 manifest 顶层声明 `"backgroundService": true`。宿主按此字段跳过空闲停止；它不意味着强制页面可见，也不改变手动停止、禁用和应用退出行为。当前没有通过快捷键或普通业务命令自动重新激活已停止插件的机制，因此常驻命令入口不能依靠页面可见性保活。

| 常驻插件 | 无可见页面时仍需要提供的能力 |
| --- | --- |
| `view-editor` | Ctrl 快速编辑和编辑当前 View 的快捷键 |
| `view-switcher` | Alt+S 切换 View 的快捷键 |
| `workspace-manager` | 重开管理窗口、工作区命令和网页工具栏维护 |
| `markdown-container` | 隐藏状态接收内容、ACP 结果和后续交互更新 |
| `fyde_rhythm` | 输入法处理 |
| `acp` | Agent 会话和后台问答 |
| `mcp-gateway` | 外部工具连接和宿主命令调用 |
| `command-templates` | 命令模板与延后执行的交互回调 |
| `clipboard-actions` | 自有配置命令与显式跨插件快捷键预设；不注册 ask 包装命令 |
| `system` | 静默截屏命令，无页面或常驻采集线程 |

没有产品常驻职责的插件使用默认空闲回收。内置包在下次宿主启动时从分发目录各插件的 manifest 同步 `backgroundService`，保留用户现有启用/禁用状态。

内置包与安装包共用 `overlay.package.*`。禁用会跨重启保留，运行时 stop 不改变 enabled；移除内置包留下目录记录，重启不再自动加回。分发同步保留启用状态，并移除已不在当前分发清单中的内置目录项；用户自行安装的包不受影响。required 依赖先启动，缺失/禁用或依赖环给出明确错误；optional 依赖不可用不阻止插件启动。普通目录停用/停止/移除必需依赖时，要求先停止仍运行的依赖方。

Script 激活等待和卸载等待会推进主线程队列。stdout 读取线程只收发协议并投递工作，不等待宿主执行完成，因此同插件命令重入不会堵住响应通道。队列有容量上限，未完成任务通过回调门保护实例寿命。失败插件的 Agent/MCP 子进程通过 Windows Job Object 一起终止。

## MCP 调用范围与转换

默认工具集合为空。调用方选择的名称集合绑定到 MCP server，Agent 参数不能扩大它。范围随宿主组合命令、延时任务以及脚本 `host.call` 的异步上下文传递；未选中的下游命令被拒绝。宿主固定实现步骤在所选命令内部执行，避免移动 View 时因内部 resize/save 操作未单独列出而失败。

这是命令分发范围。原生/Node 插件仍是受信任代码；允许启动程序、执行任意代码等工具本身具有相应能力，此机制不是操作系统沙箱。

非 object 根 Schema 在 MCP 中包装成 `{value: ...}`，调用宿主时还原原始值，保留 boolean/null 等类型。输入与输出都重定位本地 JSON pointer `$ref`，保留独立 `$id` 资源；`const`、`default`、`enum` 中的业务数据不会被当作 Schema 引用改写。

## 覆盖和回归

2026-10-04 的默认产品 API：219 个非输入法命令，166 个宿主命令、53 个插件命令。全部显式声明输入 Schema；643 处命名输入字段均有说明。矩阵、步骤、快捷键变更、权限选项、prompt 互斥条件等已增加具体结构和约束。

53 个非输入法插件命令均声明输出 Schema。宿主的 166 个命令本轮未补输出 Schema；输出仍是可选契约，不能把输入覆盖率称为输出覆盖率。字段说明存在率也不等于自动证明所有运行时语义。

`tests/expected_non_ime_commands.json` 是测试的预期注册集合，不参与运行时注册。测试同时验证该集合、实际注册字段和错误参数，防止“注册失败的命令从分母消失”。

```powershell
ctest --test-dir build --output-on-failure
node tests/plugin_boundary_runtime_test.mjs build/overlay_host.exe
node tests/acp_runtime_test.mjs build/overlay_host.exe
```

真实宿主测试使用隔离 data-dir，并应顺序执行以避免控制端口冲突。设置 `OVERLAY_TEST_REAL_HOST=ON` 后，边界与现有真实宿主回归一起注册到 CTest。
