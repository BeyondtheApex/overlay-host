# View 编辑器

默认 **Ctrl+Shift+R** 编辑当前焦点 View；也可以调用 `view-editor.open {"view":123}` 指定目标。命令和建议快捷键由插件入口注册，宿主仅提供共享能力、冲突裁决和配置保存。

遮罩有移动柄、四条边和四个角。拖动时遮罩实时预览，目标 View 保持原样，释放鼠标后只提交一次变换；取消指针操作不提交。透明度和页面缩放可连续调整，每次调整后遮罩保持打开，点击“完成”或调用 `view-editor.close` 才主动关闭。目标／所属原生窗口销毁时清理会话；目标临时隐藏时辅助层随之隐藏，目标恢复后继续编辑。透明度为 0 时仍能使用遮罩恢复透明度。

| 命令 | 参数与结果 |
| --- | --- |
| `view-editor.open` | 可选 `{view}`，省略取逻辑焦点。立即回复，页面初始化串行进行 |
| `view-editor.status` | 返回 `{page,view,target,error}`，可检查异步打开失败原因 |
| `view-editor.snapshot` | 返回目标、局部矩阵、输出／相机投影、透明度、zoomLevel；无活动目标返回 null |
| `view-editor.apply` | `{view,matrix?,expected?,opacity?,zoomLevel?}`；矩阵提交必须携带拖动开始的 `expected` 矩阵，拒绝覆盖期间发生的外部变更 |
| `view-editor.close` | 关闭编辑器 Page 和会话 |

当前 UI 使用正交相机，拖动在目标局部 XY 平面中计算，保留旋转、深度和第三个基向量；不提供三维属性控件。支持桌面输出和独立原生输出中可调整的 Page View。实际可操作能力以 `overlay.runtime.inventory` 的 `canTransform`、`canSetOpacity` 等为准。

## 宿主共享能力

`overlay.view.transform` 对指定 View 设置完整局部变换。可传 column-major 4×4 仿射矩阵，或 `position:[x,y,z]`、`rotation:[rx,ry,rz]`、`scale:[sx,sy,sz]`。旋转为弧度，组合顺序为 `T * Rz * Ry * Rx * S`；TRS 形式是整体设置，省略项使用位置／旋转 0、缩放 1。矩阵索引 12、13、14 是局部平移。

```json
{"command":"overlay.view.transform","arguments":{"view":123,"position":[20,30,140],"rotation":[0.15,0.2,0.1],"scale":[600,350,1]}}
```

前两列长度定义 View 宽高，允许 1–8192。浏览器 View 通过现有 tab placement 持久化；插件／独立 Page View 经其现有呈现状态更新，并保留所在输出及节点父级。原生 ABI 的 `ovl_transform` / `update_node` 同样提供完整矩阵，不新增二维专用 ABI。

`overlay.page.zoom.set {"page":456,"level":2}` 设置 CEF zoom level，允许 -10 到 10；比例是 `1.2^level`，不是百分数。`overlay.page.status` 返回 `zoomLevel`。缩放属于 Page，因此同一 Page 的多个 View 共享缩放。

`overlay.scene.view.overlay {"view":789,"parent":123}` 设置辅助层的所属 View，parent 为 0 解除。辅助层随所属 View 的可见性和输出有效性变化，点击其控件不抢走目标逻辑焦点；渲染与拾取使用同一层叠规则。关系只允许一层，拒绝环和嵌套辅助层。

## 插件页面桥接

原生和脚本插件使用所属包的 `ovl-plugin://<plugin-id>/...` 页面获得 `window.overlay.host.call`。资源目录、页面归属、插件存活和主文档来源由宿主检查；导航到其他来源不会继承宿主桥接权限。管理面板已使用相同机制，没有专用可信 file URL 分支。

插件如需请求自己 Page 中的动作，可调用：

```json
{"command":"overlay.plugin.page.request","arguments":{"page":456,"method":"my-plugin.action","payload":{"action":"example"},"requireTextFocus":false}}
```

宿主只向调用插件拥有的 Page 派发 `{method,payload}`，在 payload 中加入 `requestId`。Page 完成后调用 `overlay.page.complete {requestId,result}`，失败返回 `{requestId,error}`；请求上限 5 秒，仅对应 Page 可以完成它。`requireTextFocus:true` 要求当前有桌面 Overlay 文本焦点，并注入 `payload.targetPage`。Fyde 的输入法动作和默认键由 Fyde 自己注册，宿主不再持有其具体动作列表。

## 验证

- `node tests/view_editor_tests.mjs`：投影、全部八个缩放柄、三维基向量保留、单次提交、过期编辑拒绝和页面销毁后的会话清理。
- `node tests/view_editor_runtime_test.mjs build/overlay_host.exe`：隔离数据目录下的真实 Win32 鼠标、CEF UI、拖动预览／提交、透明度恢复、页面缩放、原生输出、插件桥接和清理。
- 可设置 `OVERLAY_TEST_PHYSICAL_SHORTCUT=1` 使用真实 Ctrl+Shift+R 打开。物理输入测试需要空闲交互桌面，其他键鼠输入可能干扰结果。
