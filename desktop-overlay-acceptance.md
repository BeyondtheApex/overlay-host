# 可编程桌面场景合成宿主：验收清单

日期：2026-09-27 · 对应规范：`desktop-overlay-spec.md` v0.7；开发同时遵守 `ai-work-rules.md`。

## 2026-10-02 桌面 View 显示范围

- 设置页提供横向与纵向两个双端区间滑块，显示左/右/上/下偏移百分比，松开、键盘调整自动保存，并提供恢复全屏按钮。范围不重排、不缩放现有 View。
- `node tests/desktop_bounds_runtime_test.mjs build/overlay_host.exe` 在隔离数据目录启动真实宿主：底层 Win32 窗口与满屏 CEF View 使用不同纯色，实际屏幕像素证明只有中间区域渲染，四边显示底层窗口。
- 四边真实鼠标点击都到达底层窗口；中心点击到达 CEF；从中心拖出范围后，capture 释放，边缘继续可点击。topmost 辅助 View 同样遵守边界。
- CDP 原生指针事件拖动设置滑块验证自动落盘；重启验证设置与桌面 Output clip 相同；独立管理窗口保持完整范围，错误/交叉/零面积输入拒绝写入。Core 测试覆盖小数边界取整、输出 resize、辅助层与恢复全屏；Storage 测试覆盖旧配置默认全屏、保存恢复和非法值。
- 截图：`build/desktop-bounds-desktop.png`、`build/desktop-bounds-settings.png`；构建日志 `build/desktop-bounds-build.log`。CTest 8 项通过、剪贴板环境测试跳过。

## 2026-10-02 View 设置持久化

- `node tests/view_persistence_runtime_test.mjs build/overlay_host.exe` 使用隔离 Profile，经过正常退出、强制终止和多次真实重启，验证 MD、native sample、固定网页的非居中位置和尺寸保持一致。
- View Editor 提交的 MD 变换、透明度和页面缩放重启后恢复；交互、置顶、隐藏状态以及网页额外显示设置均验证。辅助 toolbar 的四角随恢复后的主 View 对齐。
- MD 内容、独立 Tab、当前选中项和滚动设置重启恢复；显式 destroy 不自动重开，之后 show 保留内容和位置。不同 Profile 相互隔离，Switcher / View Edit / IME / toolbar 没有独立持久布局记录。
- 记录：`build/view-persistence-result.json`、`build/view-persistence-build.log`。现有 `markdown_container_runtime_test.mjs` 与 `webpage_toolbar_runtime_test.mjs` 通过真实输入、导航、缩略图及工具栏回归。
- 边界：插件须为用户管理的主 View 绑定稳定键，当前内置 sample 与 MD 已接入。已有但未写入磁盘的旧位置不可自动推断；低层 Scene 操作与临时 View 不视为用户提交。持久文件使用当前 Profile，原始 Page/View/Output ID 不落盘。

## 2026-10-02 View 切换器与菜单修复验收

- 左右 Alt+S 首次触发显示非交互置顶缩略图条，保持 Alt 再按 S 切换，松开 Alt 提交隐藏；单按 Alt 不显示，系统 Alt+Tab 保留。外部焦点下也能打开并聚焦隐藏 View。快速按下/松开在插件串行队列内完成，不发生松开后迟到显示。
- CEF popup 显式记录所属 View；点击菜单保持父 View 焦点。菜单渲染和拾取使用相同父级层叠排序，不再使用独立常数 order；父 View 隐藏、解绑或销毁后辅助层不可见且不可拾取。独立窗口菜单不再套用父文档的 passthrough 或标题栏动作区域。
- 真实桌面测试覆盖高 order=20000 的 topmost 父 View、连续菜单选择，以及插件停止后的默认绑定/页面清理。回读测试覆盖静态页面、24 次取消、16 个未领取结果的超时回收；1 FPS 下命令泵保持响应。
- `overlay_keyboard_capture_tests` 通过下游 hook 检查外部、原生和 Overlay 三种焦点域。显式 Alt+Tab 绑定仍可捕获完整配对；当前 Alt+S 默认只捕获 S，Alt 原事件放行，按输入顺序观察 Alt 释放。没有 Alt+Tab 绑定时系统切换的四个事件全部放行。
- 新建 `about:blank` 原生测试页的合成 popup 首帧纹理问题尚未确认影响实际管理面板；管理面板选单按用户观察正常。按用户要求不继续扩展这项调查。合成探针需显式设置 `OVERLAY_TEST_SYNTHETIC_NATIVE_POPUP=1`，不将其作为管理面板故障或默认测试已通过的依据。
- 构建命令：配置 VS 2026 x64 环境后 `cmake --build build --parallel 4`。回归命令：`ctest --test-dir build --output-on-failure` 和 `node tests/switcher_popup_runtime_test.mjs build/overlay_host.exe`。剪贴板测试在用户剪贴板非空时主动跳过。

这里更新上述特定路径的验收状态；下文较早记录中的跨布局、复杂编辑器、系统 TSF 等范围不由这些回归代替。

View 编辑器由 `plugins/view_editor` 独立拥有命令、建议快捷键和 UI；默认 Ctrl+Shift+R。拖动期间只实时更新遮罩，释放鼠标后提交一次目标变换，透明度和 Page zoom 修改不自动关闭遮罩。宿主提供矩阵／TRS 六自由度变换、Page zoom、辅助 View 归属与通用插件 Page 请求；当前遮罩 UI 处理正交输出的二维拖动和缩放，并保留目标的三维基向量。契约和验证入口见 `plugins/view_editor/README.md`。

**当前状态：核心控制面、原生与 JS/TS 插件 ABI、CLI、单实例窗口、CEF OSR、CEF GPU Surface 桥接、Slang-RHI D3D12 合成和 DirectComposition 透明输出已在本机完成构建及运行验证；输入路由、iframe/ShadowRoot 区域合成、插件回调安全停用和主线程控制面调度已实现。多 pass、TSF/IME、GPU 恢复和跨后端能力仍未实现。** 清单按能力组织，不要求为了形式上的阶段边界反复拆分实现。

## 当前实现盘点

以下盘点以当前工作区代码为准，不把规范中的目标接口当成已存在能力。

### 已实现并已构建验证

- CEF OSR 页面由原生插件通过 `create_page` 提供 URL；页面 Surface 经 CEF GPU 回调、D3D11 资源桥接、Slang-RHI D3D12 场景绘制和 DirectComposition 输出显示。
- 原生 C ABI 插件可注册命令、创建/销毁 Page、创建/更新 Node、更新/绑定 View 和销毁实体；CLI 通过 TCP JSON-lines 控制面调用同一场景对象。
- Scene 支持父子 Node、重挂载、递归可见性、矩阵变换、层级排序、View/Surface 绑定和基于 Camera 的 3D 面片拾取。
- 覆盖层使用虚拟桌面真实尺寸；按光标所在 DOM 区域动态切换 `WS_EX_TRANSPARENT`，捕获区域接收鼠标、其他区域交给下层窗口；Raw Input 队列有固定上限。
- CEF 主文档支持基础 `data-ovl-input="capture|passthrough"` 区域快照、3D UV 命中和鼠标移动/点击/滚轮转发。示例插件页面包含 capture 按钮。

### 部分实现

- 输入：未聚焦桌面 View 时使用 Raw Input；聚焦后由低级键盘钩子先入宿主队列再阻止系统投递。两条路径共用 `InputRouter`，输入框焦点通过 `OVL_INPUT_FLAG_TEXT_TARGET` 选择应用内 IME；未消费事件回退到 CEF。修饰键和锁定键按队列维护，点击外部恢复放行。鼠标按下后持有 Win32 capture；透明非激活 HWND 的系统 TSF/IME 集成仍未完成。
- DOM 输入：桥接已注入每个 CEF Frame，Frame 局部区域与嵌入矩形在宿主递归合成为 Page 坐标；桥接包装 `attachShadow` 并分别观察开放和 closed ShadowRoot。popup/select 的显示和输入、跨源与动态 iframe 的端到端验证仍未完成。
- Web 页面：CEF 可以加载任意 URL，并可通过 `overlay.page.navigate` 在保留 Page/Surface/View 身份的前提下导航；网络页面、Cookie/localStorage 会话、下载、剪贴板和 popup 尚未完成逐项验证。DevTools 原生窗口已验证可打开/关闭；宿主对 CEF 154 启用 in-process GPU 以保持 OSR 共享纹理稳定。
- GPU/场景：基础透明面片路径可用；每帧记录 accepted、applied、ready、presented/failed 与对应 scene generation，`overlay.frame.status` 只返回最后完成帧。CEF Page 可通过控制面或原生 ABI resize，触发 CEF `WasResized`、Surface generation 更新并隐藏过期 popup。多 pass、模糊/遮罩、材质/渲染图插件 ABI 和第二图形后端未完成。
- JS/TS 插件：受宿主管理的 Node 24 运行时可加载 `.js`/`.mjs`/`.ts`/`.mts` 包；脚本可使用 Node 文件、进程、网络功能，通过同一控制面创建/查询场景与页面，动态注册命令、输入订阅和快捷键。停止时先拒绝并等待在途命令/输入回调，再撤销注册并结束子进程。热替换尚未实现。
- 插件生命周期与包：原生 DLL 回调也使用相同的在途闸门，停止等待已进入回调结束后才卸载。目录与 ZIP 包先解压/复制到隔离暂存目录后才安装，失败的新版本保留为禁用安装记录，并恢复旧活动版本；`overlay.package.link` 记录开发源目录、不复制也不在移除时删除源目录。原生跨版本数据/缓存位于宿主数据根。restart-required 策略仍未实现。
- 主线程调度：宿主绑定 UI 线程后，TCP 命令和 operation 工作线程提交的命令都排入帧循环执行；核心单元测试中未绑定时仍同步执行，避免测试依赖宿主窗口。
- Browser Profile 与存储：`overlay_storage_tests` 覆盖隔离、旧 schema 拒绝和保存失败；`tests/profile_runtime_test.mjs` 用独立临时数据根跑真实 CEF，验证 Cookie/localStorage 跨重启、管理上下文和 Profile 间隔离、活动工作区恢复及窗口状态命令。不清理或迁移非构建目录的用户数据根。
- 命令线程边界：TCP、脚本插件与原生插件查询共用宿主执行器；主线程执行 handler 时不持有队列锁；停止原生插件会取消等待中的查询。逐帧 Scene/Input ABI 仍是有类型的直接调用。

### 尚未实现

- JS/TS 的窗口专用 ABI、安装持久化和热替换流程。
- 插件归档/开发链接和热替换流程。
- 服务就绪探针/重启策略、持久任务恢复和完整资源 owner 回收。事件总线已有每订阅者有界队列，满载丢弃最旧事件并可查询丢弃计数；共享缓冲已有受限宿主内二进制资源实现，但尚无原生选区/截图生产者或跨进程共享映射。
- CEF renderer/GPU 重启、GPU lost、设备切换、尺寸连续变化和跨输出恢复。
- 完整浏览器功能（书签、下载管理、历史记录 UI、站点权限/隐私控制及跨设备同步）；工作区当前只保存最后 URL/title 与活动选择，不保存完整页面导航栈。
- 透明非激活 HWND 的系统 IME/TSF 集成，以及跨布局、跨显示器和复杂编辑器的完整文本编辑验收。
- popup/select 的 DOM 输入命中、跨源/动态 iframe 与 ShadowRoot 的端到端验收，以及独立窗口 Output 与覆盖层共用输入路由。

### 当前输入路由

```text
WM_NCHITTEST
  -> Scene::pick
  -> View UV
  -> 合成后的 Frame/ShadowRoot DOM 区域快照
  -> capture: HTCLIENT + CEF 鼠标事件
  -> passthrough: HTTRANSPARENT

未聚焦：WM_INPUT
聚焦桌面 View：专用消息线程 WH_KEYBOARD_LL -> SPSC 入队后返回 1（不等待 WM_INPUT）
  -> OverlayWindow 原始输入队列 / 捕获按键队列
  -> 主循环 drain，按系统输入时间稳定合并
  -> InputCoordinator（View/Page 目标、DOM 文本焦点、键盘状态）
  -> InputRouter（订阅、优先级快捷键、TEXT_TARGET 输入法、宿主内消费）
  -> IME 组合/上屏，或未消费事件回退到 CEF
```

2026-10-01 键盘捕获回归证据：重新构建 `overlay_host`，`overlay_keyboard_capture_tests`、`overlay_core_tests`、`overlay_manager_ui_tests` 全部通过。键盘测试使用实际 Win32 hook / Raw Input / `SendInput`，验证未聚焦时两个事件放行、聚焦时两个事件恰好入队一次且下游为零、文本标记、Shift/Ctrl/CapsLock、跨焦点的按键配对、原生焦点下释放修饰键和队列拒绝时放行。CEF 在测试中使用无浏览器实现，因此这个测试本身不代表文本上屏验收。

同日另用独立临时数据根运行真实 CEF/Fyde：通过 `SendInput` 点击输入框并输入 `nihao`、空格，验证上屏“你好”；切 ASCII 后输入 `Ab` 得到“你好Ab”；点击同一 View 空白处后 F24 仍恰好投递一次且不修改文本，点击外部后 F24 不再进入该 Page。测试宿主已正常退出。完整跨布局/复杂编辑器验收仍待补充。

2026-10-01 专用钩子线程与插件置顶补充验收：

- `overlay_keyboard_capture_tests` 新增主线程停止泵消息 100ms 的回归，验证捕获线程仍完成两次入队、没有下游泄漏，恢复主线程后恰好消费两次。
- `overlay_core_tests` 验证普通/焦点/topmost 层、同层 order/id、非交互和透明 View、取消声明及更新保留声明；透视 Camera 维持原规则。
- 真实 CEF + D3D12 + DirectComposition：将 order=-9999、z=900 的绿色 topmost 页面盖在 order=5000 的焦点页面上，屏幕像素为绿色；取消 topmost 后为底层白色，再注册后恢复绿色。实际鼠标点击投递给绿色页面。
- 真实 Fyde 候选窗口压在焦点页面和焦点边框之上，点击“你好”成功上屏，随后 ASCII/Shift 输入得到“你好Ab”；再次组合后候选 View id 改变且 topmost 保留。View 空白和外部点击路由回归也通过。证据：`build/input-topmost-runtime.txt`、`build/ime-topmost-verified.png`；测试使用独立临时数据根，不修改用户 Profile。

2026-10-01 同时输入布尔命令补充验收：`overlay.commands.list` 报告 `overlay.input.shared.set` 的 `argumentType: "boolean"`；`get` 默认返回 `false`，对象参数 `{ "enabled": true }` 被拒绝且不改变状态。专用 Win32 下层测试窗口取得 OS 前台焦点后，`true` 状态下从 Overlay 点击到下层、再从下层点击回 Overlay，两次 F24 均同时进入下层窗口和 CEF View，DOM 输入框焦点保持。共享模式下再输入 `Ab`，Overlay 文本变为“你好Ab”，下层窗口同时收到键盘／系统输入法消息。回到 Overlay 后设置 `false`，下层不再收到按键；再次开启、点击下层再关闭，Overlay 焦点被清除，下层继续收键。`overlay_keyboard_capture_tests` 另覆盖开关、放行、保留焦点及恢复独占捕获；`overlay_core_tests` 覆盖通用命令层的 boolean 校验和类型发现。真实窗口记录：`build/input-shared-runtime.txt`。

延迟探针 `overlay_keyboard_latency_probe` 使用生产 `KeyboardCaptureHook` 和生产 SPSC 队列，只注入 F24；每组 100 次，UI 每次人为停顿 50ms，独立下游观察线程持续泵消息。测量为 `SendInput` 开始至下游 hook 收到 keydown，捕获组改为至宿主队列入队；不是应用文本上屏延迟。结果保存于 `build/keyboard-latency-after.txt`：

| 路径 | 平均 ms | P50 ms | P95 ms | 最大 ms |
| --- | ---: | ---: | ---: | ---: |
| 无宿主钩子基线 | 0.242 | 0.224 | 0.369 | 0.454 |
| 生产钩子关闭捕获、放行 | 0.329 | 0.286 | 0.530 | 1.714 |
| 生产钩子开启捕获、入队 | 0.260 | 0.237 | 0.433 | 0.704 |

此前主线程钩子的同类 50ms 停顿实验（20 次）平均为 46.196ms，无钩子基线 0.286ms。本次放行相对本次基线的平均差为 0.087ms；不同样本数的结果仅用于说明已移除 UI 停顿依赖，不作为所有机器的固定延迟保证。探针是手动构建/执行目标，不放入按延迟阈值判定的 CTest。

本轮输入证据：`build_cef` Debug 重新构建了 `overlay_core_tests`、`overlay_host` 和示例插件；`ctest --test-dir build_cef -C Debug --output-on-failure` 通过。测试覆盖 InputRouter 的优先级、宿主内消费、焦点目标、Ctrl+K 快捷键状态机和注销。实际启动 `build_cef/overlay_host.exe` 后，CLI `overlay.input.status {}` 返回 `code=0`、`rawInputOnly=true`、`systemConsumption=false`，随后 `overlay.shutdown {}` 正常停止宿主。

本轮脚本插件证据：`overlay_core_tests` 临时创建 TypeScript 包，实际启动 Node runner，注册 Ctrl+K 和动态命令；测试验证路由消费、回调计数和停止后命令撤销。手工宿主冒烟加载 `build_cef/script_sample` 后，`overlay.script.load`、`script.sample.status`、`overlay.script.list` 和 `overlay.script.stop` 都返回 `code=0`，停止后 `script.sample.status` 返回 command not found。

本轮插件目录包证据：测试覆盖安装启用、禁用、同 ID 版本切换、重建 ControlPlane 后恢复启用版本和移除；真实宿主通过 `overlay.package.install` 将脚本包复制到 `build_cef/data/plugins`，重启后 `script.sample.status` 仍返回成功，随后 `disable`、`remove` 成功且命令不可再调用。

本轮 operation 证据：`overlay_core_tests` 覆盖 0ms `overlay.status` 任务完成和 1 秒延迟任务取消；真实 CLI 提交后返回 `{"operation":1}`，查询返回 `state:"succeeded"` 及 `overlay.status` 的结果。

本轮服务进程证据：核心测试启动带 stdout 的 `cmd.exe` 服务，验证日志与 running 状态，再停止并验证 stopped；CLI `overlay.service.start` 返回 service=1，query 返回 `running:true` 和 `cli-service-ready`，stop 后宿主正常关闭。

本轮生命周期与调度证据：新增独立 `overlay_lifecycle_test_plugin.dll`，其命令故意阻塞 150ms；核心测试在命令在途时并发 stop，验证 stop 等待回调结束、随后命令从注册表消失且 DLL 可释放。脚本回调使用同样闸门，插件不能从自己的活动回调中停用自己。目录包安装先复制到 `.installing` 暂存目录再原子改名；故意激活失败的 3.0.0 版本保留为禁用记录，2.0.0 活动版本被恢复。宿主绑定 UI 主线程后，TCP 命令和 operation worker 通过主循环任务队列执行；队列上限为 1024，宿主关闭时拒绝新任务。`overlay_core_tests`、CEF 宿主构建和三次重复核心测试均通过；实际宿主 CLI 冒烟验证 `overlay.status`、`overlay.task.schedule`、`overlay.operation.query` 和 `overlay.shutdown` 均返回成功。

本轮帧、包和 resize 证据：`overlay.frame.status` 由主循环在 `present` 成功后更新，实际宿主 CLI 返回 `phase:"presented"`，accepted/applied/ready/presented generation 一致；避免将正在执行的帧错误报告为已呈现。核心测试验证 ZIP 安装、解压后的脚本启动、移除时保留原 ZIP，以及开发链接不复制/不删除源包。实际宿主调用 `overlay.page.resize {"page":1,"width":800,"height":600}` 返回成功；后续 `overlay.scene.query` 显示 CEF Surface 尺寸 800x600、generation 递增。该证据证明常规 resize 路径，不代替设备丢失、连续压力或 CEF GPU 子进程重启验收。

本轮 Web 控制面证据：TCP JSON-lines 请求可带 `requestId`；真实宿主对同一 `overlay.page.create` 请求重试两次均返回同一 `page=2,node=6,surface=7,view=8`，同 ID 用于 `overlay.status` 返回结构化冲突，避免重试重复创建。`overlay.page.navigate {"page":1,"url":"file:///G:/ai/plugins/sample/page.html"}` 返回成功，导航前后 Scene 中 Page 1 的 Node/Surface/View 身份不变，而 Surface generation 从 0 变为 1。该项实现可重复控制，不等同于 Cookie/localStorage、DevTools 或网络页面验收。

本轮共享缓冲证据：`SharedBufferManager` 以资源 ID、owner、MIME、generation 和 64 MiB 总容量管理宿主内字节数据；控制面提供 `overlay.buffer.create/read/query/list/release`，单次读取限制 1 MiB。核心测试覆盖 base64 创建、偏移读取和释放。实际 CLI 创建 `hello world` 后，从 offset 6 读取返回 base64 `d29ybGQ=`，释放成功。此实现用于后续截图/OCR/选区生产者传递资源 ID，不把大块数据放入事件流；当前不包含跨进程共享内存或选区 UI。

本轮事件背压证据：EventBus 发布线程只向每订阅者有界队列入队，慢订阅者在容量为 2 时不会阻塞 100 次发布，溢出事件计数可查询；取消订阅会停止并回收消费线程。核心测试覆盖慢回调、丢弃计数和注销。

当前构建证据：Visual Studio 18 Community + MSVC 19.51 可完整编译 CEF 宿主、CLI、示例插件和核心测试；`overlay_core_tests` 已通过。宿主从 `G:\ai` 启动后记录 `CEF initialized`、`plugin created page 1 surface 4 node 3 view 5`；屏幕截图 `build_cef/plugin_page_latest.png` 显示 `plugins/sample/page.html` 的 DOM，执行 `overlay.plugin.stop` 后截图 `build_cef/plugin_page_after_stop.png` 中面板消失。该证据只覆盖已实现链路，不代表下列未实现能力已完成。

本轮补充证据：`overlay.page.create` 创建第二个独立 Page（page=2, surface=7, node=6, view=8）；`overlay.scene.node.update` 可隐藏 node=3，`overlay.scene.node.children` 返回父节点下的两个子窗口；`overlay.scene.pick` 在 1280x720 正交相机中心返回 view=5；`overlay.page.destroy` 后 page=2 的 Page/Surface/Node/View 从场景查询中消失。`overlay_core_tests` 覆盖父子重挂载、递归销毁、祖先隐藏和 3D pick。

3D 树管理接口：`overlay.scene.node.create/update/reparent/children/batch`、`overlay.scene.view.update/bind`、`overlay.scene.pick`、`overlay.page.create/update/destroy` 和 `overlay.scene.output.bind_camera` 已接入统一控制面；原生插件 ABI 同步提供节点、View 和实体操作函数。变换使用同一 SceneSnapshot 进入渲染和拾取，父节点隐藏会递归隐藏子窗口，父节点销毁会递归回收后代。

输出尺寸修复证据：宿主日志记录 `virtual desktop output: 2560x1440 at 0,0`、`scene camera/output: 2560x1440`，Win32 窗口实际 client rect 为 `2560x1440`。截图 `build_cef/full_desktop_output.png` 显示插件面片完整位于全尺寸覆盖层内；面片本身仍按插件请求的 `1280x720` 尺寸布局。

输入旁路证据：宿主运行期间实时调用 `WindowFromPoint(640,360)` 返回下层窗口而不是 `Overlay Host`；加入 `WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE` 后覆盖层仍正常显示，截图 `build_cef/clickthrough_render_verified.png` 可见。Raw Input 使用 `RIDEV_INPUTSINK` 注册，事件队列上限为 4096，主循环读取不转发 legacy 输入。`overlay.shutdown {}` 提供无鼠标的清理出口。

状态使用：未开始、实现中、待验证、通过、失败、不适用。通过必须附构建版本、环境、步骤和实际证据；不适用必须写原因，不能用来省略当前阶段强制要求。

## A. M0：进程、控制面与插件边界

- [ ] **A01 并发单实例**：并发启动至少 10 个启动器，只有一个宿主；CEF 子进程正常运行。
- [ ] **A02 启动竞态**：人为延迟 IPC 就绪，启动器等待／返回明确错误，不重复创建宿主。
- [ ] **A03 管理页幂等**：重复显示管理器仅有一个逻辑实例；隐藏后能唤起。
- [ ] **A04 客户端独立**：CLI 退出后任务和已有对象继续存在；多个 CLI 可同时连接。
- [ ] **A05 协议失败可见**：版本不兼容、无效命令、参数错误、宿主断开有结构化错误和非成功退出码。
- [ ] **A06 请求可重试**：提交后断连再重试，幂等操作不重复创建对象，能查询原 operation。
- [ ] **A07 动态命令**：宿主／CLI 构建后，再独立编译和加载示例 DLL；新增命令可被 list、describe、help 和调用。
- [ ] **A07a 宿主级脚本 ABI**：独立 JS／TS 插件不依赖 Web 页面即可加载，调用文件／进程／网络或核心对象 ABI，并注册可被其他客户端发现的命令或服务；宿主与 CLI 无需重编译。
- [ ] **A08 二进制不变**：A07／A07a 前后记录宿主和 CLI 文件 hash，证明没有重新构建或替换它们。
- [ ] **A09 ABI 拒绝**：错误 ABI 版本、结构大小、依赖、平台架构被可诊断地拒绝，不崩溃。
- [ ] **A10 入口失败清理**：插件入口初始化中途失败，不发布半注册命令；宿主回收已登记资源，插件停止自己创建的线程／服务，失败原因可查询。
- [ ] **A11 所有权**：每个测试资源能定位 owner；停止一个插件不删除另一个插件拥有的资源。
- [ ] **A12 停用与卸载**：在途回调未结束时不卸载 DLL；restart-required 插件停用后不被强行释放。
- [ ] **A13 统一入口**：管理页、CLI、JS／TS 插件 ABI 和原生插件 ABI 对同一个操作读取相同状态和错误语义，无界面或传输专属隐藏逻辑。
- [ ] **A14 程序化插件包**：两个原生插件采用不同内部目录，通过最小加载描述找到入口；入口代码注册命令并定位各自资源。改变进程工作目录后仍可用，无需向宿主声明固定页面／服务目录。
- [ ] **A15 安装与移除**：从目录及归档安装，区分仅安装／启用和各自失败；归档不会写出目标目录。开发链接复用入口流程，重启保持选用版本与启用状态，移除后安装产物清理且默认保留数据。
- [ ] **A16 版本切换**：同 ID 仅一个活动版本；更新不覆盖使用中 DLL，可卸载版本安全切换，需重启版本在重启后生效。激活失败保留旧包并报告恢复／停用状态；验证数据不会被当作包回退自动覆盖。
- [ ] **A17 开发约束**：构建明确使用 C++23；本阶段评审记录类／文件职责及必要拆分、新 ABI 的当前使用者。无为未来功能预建的后台工作、重复包装层或无意义深目录；不按行数机械拆文件。

## B. CEF 核心 Web Surface 后端与输出

- [ ] **B01 GPU 通路**：确认使用 OnAcceleratedPaint 和应用持有的 GPU 纹理；记录图形诊断，正常链路无截图／CPU readback 替代。
- [ ] **B02 资源寿命**：连续尺寸变化、CEF 资源更新后无临时句柄越期使用；应用纹理可稳定被多个消费者引用。
- [ ] **B03 两个活页面**：同时显示两个可区分的动态 Page，帧计数独立推进，网络内容能正常加载。
- [ ] **B04 后台出帧**：关闭／隐藏管理页、切到其他应用后，要求持续渲染的 Page 继续更新。
- [ ] **B05 不重复页面**：管理器预览复用原 Page／Surface，脚本计数、滚动和页面状态一致，无第二次导航。
- [ ] **B06 输出切换**：把同一 View 从覆盖层移到独立窗口再移回，Page ID 和页面内存状态保持。
- [ ] **B07 Popup**：测试 select 下拉等弹出内容，画面、层级、位置和点击目标一致。
- [ ] **B08 会话持久化**：使用可控测试站点验证 Cookie／localStorage 跨宿主重启保留；同 Session 共享，不同 Session 按配置隔离。
- [x] **B09 调试**：为指定 Page 打开 DevTools，日志与自动化结果能关联 Page ID。
- [ ] **B10 恢复**：改分辨率、睡眠唤醒及可实施的 GPU／renderer 重启后，输出恢复或给出明确可恢复错误，无过期资源复用。
- [ ] **B11 关闭顺序**：页面关闭、插件停止、宿主退出时没有 CEF 悬挂引用、纹理泄漏或进程残留。

## C. M1：3D 场景、多 pass 与透明

- [ ] **C01 原生场景**：检查主结构，窗口管理不依赖一个全屏网页 DOM；独立页面和截图分别作为 Surface／View。
- [ ] **C02 摄像机**：正交和透视模式均可显示面片；Camera 与 Output 可单独设置。
- [ ] **C03 变换**：测试平移、缩放、旋转、非默认原点和父子组变换；结果与场景数据一致。
- [ ] **C04 Alpha**：透明、半透明、透明边缘和叠加测试无明显黑边、颜色溢出及重复 alpha 乘法。
- [ ] **C05 多 pass**：至少验证两阶段模糊和颜色／遮罩组合，能记录 pass 输入输出与执行时间。
- [ ] **C06 背景模糊**：下层变化时更新模糊，顶层文字保持清晰；只保证自有场景背景。
- [ ] **C07 效果边界**：模糊和阴影不被原图边界错误切断；损伤区域包含受影响的周边。
- [ ] **C08 透明排序**：半透明重叠、组内排序和深度规则可重复，命中顺序与定义一致；不支持的相交几何明确标注。
- [ ] **C09 裁剪**：圆角与遮罩影响画面，也按交互策略影响命中；阴影不误抢点击。
- [ ] **C10 静态复用**：仅移动／旋转静态页面，不要求每步重新执行页面布局或重新生成页面纹理。
- [ ] **C11 原子更新**：CLI 批量修改位置、尺寸、材质不出现多帧中间状态；可查询场景版本。
- [ ] **C12 原生渲染插件**：独立 DLL 注册一个实际可见的 pass 或 Surface 来源，宿主／CLI 无需重新构建。
- [ ] **C13 帧阶段**：事件能区分 accepted、applied、ready 及提交／呈现反馈，不能伪报屏幕已呈现。
- [ ] **C14 平台与 ABI 边界**：RenderCore 内部使用 `slang-rhi` 实现自有合成；Scene 语义不绑定具体 GPU API，Win32／D3D 等原生类型位于平台导入、输出及后端模块；通用 DLL 插件 C ABI 不暴露 `slang-rhi` C++ 接口或类布局。
- [ ] **C15 真实互操作**：验证 CEF GPU 资源经过平台桥接成为 RHI 可用纹理，再经 Slang pass 输出；记录设备标识、格式、资源寿命、同步与失败诊断，不以单纯 native-handle 包装成功代替完整链路。
- [ ] **C16 透明 Output**：自有合成路径通过 `slang-rhi` 渲染预乘 alpha 图像，经平台 Presentation 透明呈现到桌面；验证逐像素透明、背景可见和尺寸变化后的输出。
- [ ] **C17 多目标验证**：同一 Slang shader 至少针对 D3D12 与 Vulkan 编译，并对可用的第二后端执行最小面片／模糊渲染验证；分别记录编译、实际渲染和平台互操作结果，缺少设备时记未验证而非通过。
- [ ] **C18 Shader 重载**：经插件入口或开发工具注册 Slang shader／参数／pass；修改 shader 无需重新编译 C++，异步重载成功在帧边界切换，失败保留旧 pipeline，旧资源在 GPU 完成后释放。纯脚本包入口的安装执行另由 E16 验证。
- [ ] **C19 依赖兼容与升级**：每个构建记录确定的 Slang、`slang-rhi`、CEF 版本／提交以便复现；持续跟进上游升级，发生升级时记录内部接口适配、缓存兼容处理及受影响 GPU 链路的回归结果。缓存包含目标／版本信息，不兼容后端能力给出明确错误；使用兼容项目 SDK 的既有 DLL 验证插件边界，不要求插件获得第三方 RHI 的私有 ABI。尚未执行的升级回归单独记未验证。
- [ ] **C20 插件场景控制**：独立 DLL 批量改变相机矩阵、空间变换、Surface 绑定和合成层级，画面与射线拾取同步正确；明确共享对象可被修改，未共享资源不会因插件停止而误删。
- [ ] **C21 基础能力组合**：插件用同一资源／pass 机制完成色彩映射及计算 shader 写入纹理或 buffer、后续绘制读取的流程，并调整渲染图依赖；验证同步、结果和停止回收。增加另一效果不增加专用核心 ABI，不经逐帧 JSON／IPC 转发。

## D. M1：输入与实际画面的对应

- [ ] **D01 后台旁路**：正常用户桌面内后台接收原始键鼠；默认路径没有吞事件或注入补偿事件。
- [ ] **D02 非 hook 基线**：常规全局监听使用 Raw Input，不靠低级 hook；插件不争用进程注册目标。
- [ ] **D03 前台共存**：在桌面应用和代表性无边框游戏中验证原有操作正常，记录同时响应的默认行为；测试不能表述成对所有游戏的保证。
- [ ] **D04 无重复投递**：每次点击／按键在目标 Page 中只产生一次对应输入，不被两类系统消息重复投递。
- [ ] **D05 指针一致**：不同系统鼠标速度／加速设置下，拾取与实际显示光标一致。
- [ ] **D06 3D 命中**：旋转、透视、非均匀缩放和分组变换后，按钮、滚动与拖动正确命中。
- [ ] **D07 DPI 与屏幕原点**：混合 DPI、负坐标显示器、跨屏移动后，画面和输入对齐。
- [ ] **D08 帧状态一致**：快速连续变换时记录 input／scene generation，不能用尚未显示的新位置处理旧画面的点击。
- [ ] **D09 拖动捕获**：移出面片仍收到移动和释放；对象销毁、取消及失焦不会留下卡住的按键／拖动状态。
- [ ] **D10 原生反馈**：移动、缩放与选区不依赖 JS／CLI／AI 每事件回调；即使脚本繁忙也有可用反馈。
- [ ] **D11 文字与中文**：键盘编辑、快捷键、中文组合输入和候选位置正确；测试实际 OS 焦点变化。
- [ ] **D12 手势配置**：通过 CLI 注册、查询、修改和删除绑定，无需重编译；冲突规则明确。
- [ ] **D13 空间效果**：改变几何位置的插件效果提供对应拾取，或明确禁止交互；不接受画面与旧几何错位。
- [ ] **D14 共用路径**：覆盖 Output 与独立窗口使用同一输入路由、帧状态、场景及渲染图；平台模块负责系统接入，不另维护一套相机／拾取／手势业务逻辑。其他平台实现后复用此项验证，未实现平台不记通过。

## E. M2：插件、服务与外部控制

- [ ] **E01 宿主级脚本插件**：JS／TS 入口使用实例上下文直接调用系统／核心 ABI，并可选注册 UI、独立 Page 和可管理 View；宿主不通过扫描固定目录自动猜测插件功能。
- [ ] **E02 状态隔离**：两个插件使用相同变量／配置键不互串；共享缓冲必须显式引用。
- [ ] **E03 资源回收**：停止插件后，它登记的监听器、计时器、View、任务和服务按规则回收。
- [ ] **E04 热重载**：对声明可热卸载的插件，在使用中安全完成停止／卸载／加载，不留下旧回调。
- [ ] **E05 持久启用**：脚本插件复用 M0 安装记录；宿主重启执行所选版本入口，恢复配置及入口决定恢复的任务，不重复创建实例。
- [ ] **E06 DLL 内本地服务**：插件启动 loopback HTTP 服务并登记地址，CEF 加载其页面；WebSocket 可通信。
- [ ] **E07 外部本地服务**：插件启动独立服务进程，捕获日志，等待就绪；崩溃、重启、停止有可查询状态。
- [ ] **E08 地址与存储**：动态端口能更新页面关联；需要持久化的插件使用稳定 origin 或明确策略，不能丢存储却报告保留。
- [ ] **E09 生命周期区分**：关闭服务页面不擅自杀死仍被任务引用的服务；停止插件按声明清理它拥有的服务。
- [ ] **E10 外部控制全闭环**：外部程序可通过 CLI 完成创建插件项目、安装或链接构建产物、启停／更新／移除插件、读取帮助、调用原生命令、查询结果、取消任务和读取错误；这些操作复用核心控制面，后续可由其他协议或 SDK 接入，无需重编译宿主或 CLI。
- [ ] **E11 慢客户端**：事件消费者变慢／断开不阻塞输入和渲染，不无限增长内存。
- [ ] **E12 贴图与粘贴**：分别测试截图创建 View 和内容粘贴到实际输入框；两种操作的状态不混淆。
- [ ] **E13 选区缓冲**：快捷键触发原生可见选区，截图进入共享缓冲；其他插件按资源 ID 取得它并贴图。
- [ ] **E14 定时与取消**：相对延迟、绝对时刻、休眠恢复、重复启动和取消行为符合声明，无已取消任务残留 UI。
- [ ] **E15 无内置 AI 依赖**：不配置模型也能完成以上操作；不出现逐插件权限问答或任务确认弹窗。
- [ ] **E16 统一插件流程**：脚本包、原生包和混合包都使用最小描述及程序化入口，复用相同包根／数据路径和生命周期。至少一个纯脚本插件直接调用核心 ABI 并注册命令或服务，另一个纯脚本效果插件注册 Slang pass；无需强制配置 DSL、原生编译或核心新增业务分支。

## F. 性能与稳定性记录

测量环境必须写明：CPU／GPU／驱动、Windows 版本、内存、显示器数量、分辨率、DPI、鼠标报告率、实际 JS／TS 运行时（如启用）、CEF／Slang／RHI 版本（如启用）、实际图形后端与互操作路径、宿主提交、构建模式和插件列表。

| 场景 | 必须记录 | 预算／结论 |
|---|---|---|
| 空宿主／无可见内容 | CPU、GPU、内存、唤醒频率 | 待基线测量与冻结 |
| 静态透明面板 | 上述指标、实际出帧次数、重复 pass | 待基线测量与冻结 |
| 两个动画 Page | CEF 帧率、合成帧率、复制／pass 时间、显存 | 待基线测量与冻结 |
| 多层透明＋背景模糊 | 各 pass GPU 时间、中间纹理量、帧延迟 | 待基线测量与冻结 |
| 高报告率鼠标拖动 | 输入队列、事件丢失、交互延迟、CPU | 待基线测量与冻结 |
| 前台无边框游戏 | 无覆盖／静态／动画三种配置的帧时间分布 | 待基线测量与冻结 |
| 多屏／DPI／尺寸变化 | 出帧、资源 generation、恢复耗时 | 待基线测量与冻结 |
| 插件加载停止重复循环 | 句柄、线程、进程、纹理和内存趋势 | 待基线测量与冻结 |

- [ ] **F01 预算明确**：写下用于本轮验收的性能阈值。尚未明确时，只能报告实测值，不能宣布性能合格。
- [ ] **F02 无假降级**：记录当前 GPU 后端和真实资源路径；任何 CPU fallback 显式可见。
- [ ] **F03 空闲行为**：静态无变化时没有无意义地满速执行整个渲染图。
- [ ] **F04 资源趋势**：至少 100 次页面／插件创建停止循环，无持续累积的未回收对象；缓存增长与泄漏分别解释。
- [ ] **F05 持续运行**：至少一小时混合操作、页面动画与插件启停，无崩溃、失去输入、宿主重复实例或停止出帧。
- [ ] **F06 前台应用**：至少记录一组桌面应用与一组无边框游戏的共存结果，明确程序和显示模式。
- [ ] **F07 限制透明**：绝对置顶、系统安全桌面、独占全屏、受限输入等未覆盖条件明确记录，不作为已通过能力。

## G. 后续能力占位（不是 M1 完成条件）

- [ ] **G01** 本地唤醒与唤醒后云端 ASR。
- [ ] **G02** OCR、TTS、窗口控制与其他系统能力插件。
- [ ] **G03** macOS／Linux 的 Surface、Output 与输入后端。
- [ ] **G04** XR 摄像机／输出适配及对应 runtime 能力验证。
- [ ] **G05** 可选内置 AI 或 Rust agent SDK，不改变既有 CLI 和插件边界。

## H. 单项验收记录模板

### 2026-10-02 Markdown 与辅助 UI 回归

- `tests/markdown_container_runtime_test.mjs` 使用独立数据目录、真实 Win32 鼠标/快捷键与 CEF Page，验证 Markdown/GFM、Mermaid、KaTeX、图片、初始慢速滚动、首次交互暂停、手动恢复、底部循环、多 Tab 独立更新、工具栏随主 View 变换、链接导航及前进/后退/返回正文/刷新后的内容恢复。
- 同一测试连续三次打开 View Editor 并检查实际 Surface 首帧，验证鼠标能穿过辅助编辑遮罩落到正文，以及 Alt+S 保持正文焦点。退出或失败都会关闭测试宿主并释放按键、恢复鼠标位置。
- 缩略图回归检查 Markdown 对应 canvas 的真实像素，而非仅检查 Switcher 自身首帧；保持 Alt+S 打开，验证空白文档后更新内容、切换 Tab、自动滚动均更新缩略图。`view_switcher_tests.mjs` 同时检查延迟首帧、未变化 Surface 不重复回读、关闭停止回读与取消请求。
- 纠正上述验收范围：DOM canvas 有像素、Surface generation 非零仍不足以证明整个 Switcher 显示正常。`switcher_popup_runtime_test.mjs` 现回读 Switcher 自身的合成 Surface 并检查卡片／标题的像素变化；左右 Alt 首次打开和再次打开均通过。2026-10-02 同时用实际桌面截图确认顶部视口显示三张缩略图、标题及选中边框；修复前该 Surface 仅一个底色，动画帧不触发。
- 既有 `view_editor_runtime_test.mjs` 与 `switcher_popup_runtime_test.mjs` 实测通过，包括拖动/缩放、透明度、页面缩放、原生 Output、左右 Alt+S、弹出菜单、低帧率和插件停止清理。
- CTest：8 项通过，剪贴板环境测试返回跳过。没有将跳过项计为实测通过。
- 远程 HTTPS 图片实测可选开启 `OVERLAY_TEST_NETWORK_IMAGE=1`；默认验收使用本地图片和本地链接，不依赖外部服务。
- 历史导航回归使用 `127.0.0.1` 与 `localhost` 两个不同站点，明确检查 `pageshow.persisted` 以覆盖 BackForwardCache。反复点击工具栏后退／前进，验证 RAF 恢复、真实按钮点击、输入框聚焦，以及正文 Surface 的背景像素确实属于目标页；随后验证退回 Markdown、再次前进、返回正文和刷新。

### 2026-10-02 网页工具栏验收

- `node tests/webpage_toolbar_runtime_test.mjs build/overlay_host.exe`：实际 Win32 点击、地址栏键盘输入与 Enter、提交按钮、编辑期间保留草稿、Escape 恢复、输入返回正文、主页、刷新、跨站点 BFCache 前后导航后的实际点击、移动／缩放、Switcher 排除工具栏、取消固定／重新固定、关闭资源回收通过。测试使用独立数据目录；ASCII 输入通过实际输入法的英文模式验证。
- `OVERLAY_TEST_CAPTURE=1` 额外保存实际桌面截图 `build/webpage-toolbar-desktop.png`；检查工具栏和正文的显示。
- 核心测试覆盖初始主页经导航、数据库重开后不变，以及 v1 数据库迁移。CTest 8 项通过，剪贴板环境测试跳过；真实键盘测试与其他鼠标／键盘测试必须串行运行。
- Markdown 容器和 View Edit 的现有实机回归通过；Switcher 左右 Alt+S、实际 Surface 卡片像素和缩略图通过。
- 待解决：在现有 CEF 配置中额外创建 Page 后，示例页 `<select>` 弹层可能收到显示／尺寸回调但没有绘制帧。禁用网页工具栏、只额外创建普通 `about:blank` Page 仍复现。`switcher_popup_runtime_test.mjs` 现等待弹层实际 Surface 首帧，当前该多 Page 场景未通过，不能将整个脚本标记为通过；本次未保留针对 CEF 弹层的试验性改动。

```text
验收 ID：
状态：
宿主／CLI／插件版本和文件 hash：
环境与前提：
操作步骤：
预期：
实际：
日志／截图／录屏／性能捕获位置：
限制与待处理问题：
```

渲染录屏只能证明可见行为，不能单独证明没有 CPU readback、单实例、资源回收或未重新链接宿主；这些应分别给出对应证据。

### 2026-09-27 本轮实现证据

- 服务就绪：`overlay.service.start` 支持 `readyMarker`/`readyTimeoutMs`，核心测试等待 `service-ready` 并通过。
- CLI 实测服务 `smoke-ready` 返回 `running:true, ready:true`，日志包含 `service-ready`，随后 stop 成功。
- CEF DevTools 控制：`overlay.page.devtools.show`/`close` 可为指定 Page 打开和关闭原生 DevTools 窗口，同时保留稳定的 `127.0.0.1:9222` Remote Debugging/CDP 端点。CEF 154 在本机的 GPU 子进程会在原生 DevTools 初始化时反复退出，因此宿主启用 `in-process-gpu`；实测 DevTools browser 创建成功、宿主持续运行且 CEF Surface generation 继续递增。
- 构建：`overlay_core_tests`、`overlay_host`、`overlay_cli` 构建成功；`ctest --test-dir build_cef -C Debug --output-on-failure` 全部通过。
