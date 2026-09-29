# 代码库审计记录

审计日期：2026-09-29

范围：`src/`、`include/`、`plugins/`、`tests/`、构建配置及现有需求/验收文档。
本文件是以当前代码为准的独立审计，不把旧验收清单中的“已实现”自动视为当前正确，也不把“未实现”当作唯一问题来源。

## 记录历程

| 时间 | 引用材料 | 本次核对结论 |
|---|---|---|
| 2026-09-27 | `desktop-overlay-spec.md` v0.7 | 定义首版目标：浏览会话、统一控制面、插件、场景合成、输入和任务；明确 TSF/IME、多 pass、GPU 恢复、跨后端仍是后续项。 |
| 2026-09-27 | `desktop-overlay-acceptance.md` | 记录了 CEF OSR、基础输入、插件生命周期、工作区和包管理的构建/冒烟证据；证据主要证明路径能跑通，不覆盖并发、持久化失败和长期运行。 |
| 2026-09-28 | `desktop-overlay-capture-protection.md` | 捕获保护结论和限制仍有效；不影响本次发现的工作区、控制面和性能问题。 |
| 2026-09-29 | 当前代码审计 | 发现若干旧清单未覆盖的正确性问题，以及浏览管理实际行为不足和逐帧性能热点。复核后撤销“客户端 recv 与 stop join 必然死锁”的早期判断，见 ControlServer 条目。 |
| 2026-09-29 | `cef_runtime.cpp`、`main.cpp`、`desktop_input_bridge.cpp`、`native_output_manager.cpp` | 对照旧规范的 popup 和页面生命周期结论：桌面 popup 已有部分绘制/输入路径；独立窗口仍固定路由错误。确认 Client 积累、创建关闭竞态和管理 API 的 URL 子串授权问题。 |
| 2026-09-29 | `control_server.cpp`、`cli_main.cpp`、`event_bus.cpp` | 确认 socket 类型收窄、连接线程积累与 CLI 响应截断；性能设施已有 EventBus 丢弃计数，不能写成完全没有丢弃观测。 |
| 2026-09-29 | `browser_workspace_controller.cpp`、`workspace_store.cpp`、`plugins/workspace_manager/manager_*.js` | 专项核对日常浏览流程：确认启动显示、新建标签与导航状态同步的缺口，详见“基础浏览功能专项审计”。 |
| 2026-09-29 | `workspace_store.cpp`、`manager_controller.js`、`manager_api.js`、`native_output_manager.cpp` | 继续核对关闭标签及窗口尺寸变化：确认候补标签没有重新 attach；原生 Output 会调整全屏管理 Page，但浏览 Page 的固定矩形不会随内容区变化。 |
| 2026-09-29 | `desktop_input_bridge.cpp`、`native_output_manager.cpp`、`cef_runtime.cpp`、`manager_views.js` | 核对鼠标事件和浏览状态反馈：双击次数未传入 CEF，浏览面板没有渲染操作错误、加载和导航可用状态。 |
| 2026-09-29 | `browser_workspace_controller.cpp`、`cef_runtime.cpp`、`main.cpp` | 核对恢复与隐藏时序：全部保存标签被立即创建；创建完成前记录的隐藏状态没有在 CEF Browser 建立后应用。 |

## 已确认问题

### P1：持久化成功语义不可靠

`WorkspaceStore::create_workspace` 和 `create_tab` 调用 `save_locked(nullptr)` 后直接返回新对象（[workspace_store.cpp:55](G:/ai/src/core/workspace_store.cpp:55)、[workspace_store.cpp:75](G:/ai/src/core/workspace_store.cpp:75)）；保存失败会被丢弃，调用者仍收到成功。其他变更方法多数会返回保存失败，但内存状态已经改变且没有回滚，调用者重试/退出时会看到不一致的成功语义。

另外，`save_locked` 先写固定名称 `.tmp`，再调用 `std::filesystem::rename(temporary, path_)`（[workspace_store.cpp:46](G:/ai/src/core/workspace_store.cpp:46)）。相同写法存在于 [plugin_catalog.cpp:135](G:/ai/src/core/plugin_catalog.cpp:135)；[runtime_settings.cpp:102](G:/ai/src/host/runtime_settings.cpp:102) 则先删除旧文件再改名，删除成功而改名失败时会失去原配置。这些路径没有文件数据落盘、目录项持久性和失败恢复的明确保证；两个写入者共用同一个临时文件名也不具备跨进程互斥。需要按实际 Windows 标准库实现确认 `rename` 对已存在目标的行为，不能仅凭 POSIX/Win32 直觉断言第二次保存必然失败。旧验收主要覆盖正常写入和恢复，未覆盖磁盘/权限故障与中断。

建议：所有变更 API 传播保存错误；使用同目录临时文件、FlushFileBuffers/关闭句柄后，在 Windows 采用 ReplaceFileW（或删除/替换并保留失败恢复策略），并加入“连续两次更新、重启后读取”的测试。

### P1：工作区切换不会隐藏旧标签

`BrowserWorkspaceController::overlay.tab.select` 只更新 `WorkspaceStore`（[browser_workspace_controller.cpp:94](G:/ai/src/host/browser_workspace_controller.cpp:94)）；管理页随后调用 `overlay.page.attach`，该命令把新页面设为可见（[control_plane.cpp:493](G:/ai/src/core/control_plane.cpp:493)），但没有 detach 旧页面。结果是同一输出上多个标签同时参与合成，旧页可能遮挡新页并继续消耗 CEF 帧。

这直接解释了“浏览和管理能力不足”的一部分：选择标签应是互斥显示状态，而当前只是叠加 attach。应在工作区模型或输出控制器中维护 active page，切换时原子地隐藏旧 view、显示新 view；关闭/恢复也要清理映射并验证当前页。

### P1：控制面 requestId 幂等存在并发重复执行

`ControlServer::execute_request` 先在锁内查询幂等缓存，释放锁后执行命令，再重新加锁写入（[control_server.cpp:200](G:/ai/src/host/control_server.cpp:200)）。两个客户端可同时看到未命中并各自执行创建/安装命令，之后只有一个结果进入缓存。旧验收中的“重试返回同一对象”只覆盖串行重试，不能证明并发重试安全。

建议将 requestId 状态设为 `in-flight/done`，首次请求登记共享 future，后续请求等待同一结果；同时限制 in-flight 数量和等待超时，避免控制线程无限堆积。

### P2：Windows 控制服务器监听句柄被收窄为 int

`ControlServer::start` 把 `socket` 返回的 Windows `SOCKET` 转成 `int`，之后用这个值执行 `setsockopt`、`bind`、`listen` 并保存到 `uintptr_t listener_`（[control_server.cpp:76](G:/ai/src/host/control_server.cpp:76)）。64 位 Windows 中 `SOCKET` 是指针宽度，转成 `int` 没有保值保证；高位非零时，监听、关闭和 `accept` 都可能使用错误句柄。应在 Windows 分支全程保留 `SOCKET` 类型，仅在平台边界做无损转换。现有冒烟证据只表明测试环境的句柄值没有触发此问题。

### P2：控制服务器连接线程持续积累

接受线程为每个连接向 `client_threads_` 追加一个 `std::thread`（[control_server.cpp:149](G:/ai/src/host/control_server.cpp:149)）；客户端结束后只从 `clients_` 中删除 socket，线程对象直到 `stop()` 才 join 并清空（同文件 128 行）。长期运行且 CLI 频繁连接时，已结束线程的对象及其系统句柄仍随累计连接数增长。应在连接结束后回收线程，或改用有界执行器；同时对活跃连接和历史连接资源设上限。

### P2：CLI 截断较大的控制面响应

服务端逐字节发送完整 JSON 行（[control_server.cpp:38](G:/ai/src/host/control_server.cpp:38)），CLI 却只调用一次 `recv`，最多读取 8191 字节便返回成功（[cli_main.cpp:62](G:/ai/src/host/cli_main.cpp:62)）。`scene`、包列表、服务日志等响应超过这个长度，或 TCP 分段使一次读取只返回前缀时，CLI 会输出不完整 JSON 且退出码为 0。应按换行协议循环读取至完整响应，并处理大小上限、断连和部分 `send`；Windows CLI 的 `SOCKET` 也存在上述收窄问题。

### P1：窗口关闭后等待主线程的 TCP 请求可能阻塞宿主退出

宿主循环可以因 `window.should_close()` 退出，但关闭路径没有在停止主线程任务 drain 前发布 `ControlPlane` 的 shutdown 状态（[main.cpp:572](G:/ai/src/host/main.cpp:572)、[main.cpp:630](G:/ai/src/host/main.cpp:630)）。已进入 `execute_on_main` 的客户端在 future 等待循环中只检查 stop token 和 `shutdown_requested()`（[control_plane.cpp:831](G:/ai/src/core/control_plane.cpp:831)）；TCP 调用没有传入可取消 token。此时主线程不再执行队列，future 不会就绪，而 `ControlServer` 直到函数返回后的析构阶段才 stop/join 客户端（[control_server.cpp:117](G:/ai/src/host/control_server.cpp:117)）。只要关闭时存在这样的在途请求，就可能无法退出。应在任何退出原因下先关闭任务入口并完成/取消队列等待者，再停止 server，之后销毁 CEF 和它依赖的对象。

### P1：关闭页面后 CEF Client 积累，页面查找退化

`CefRuntime::close_page` 只请求 `CloseBrowser(true)`（[cef_runtime.cpp:796](G:/ai/src/host/cef_runtime.cpp:796)）；`Client::OnBeforeClose` 仅清空浏览器和 DevTools 引用（同文件 377 行），`clients_` 直到 runtime `shutdown` 才清空（同文件 836 行）。因此每次关闭页面都会在容器中保留一个 `Client`，至少占用 Client 本体及其持有的回调/状态。鼠标、键盘、导航、查询、关闭等操作都遍历此容器（同文件 624 行起），成本是 O(累计创建页面数)，而非 O(当前活页数)。应在关闭回调后安全移除 Client，并按 page id 建索引；同时确认回调重入期间的对象生命周期。

### P1：异步创建完成前关闭页面会丢失关闭请求

`CefBrowserHost::CreateBrowser` 是异步创建；创建代码调用成功后立即把 `Client` 加入 `clients_`（[cef_runtime.cpp:615](G:/ai/src/host/cef_runtime.cpp:615)），真正的 `browser_` 要到 `OnAfterCreated` 才设置（同文件 371 行）。`close_page` 找到 Client 后，若 `browser_` 尚为空就直接返回 true（同文件 801-805 行），没有 pending-close 标志；之后创建回调仍可建立浏览器。调用方的页面销毁路径已删除 Scene 和映射（[main.cpp:459](G:/ai/src/host/main.cpp:459)），这个晚到浏览器不再有正常生命周期归属。应在 Client 上维护 creating/closing/closed 状态，并在 `OnAfterCreated` 执行已排队的关闭，同时让销毁完成状态可查询。

### P1：管理页宿主 API 授权取决于可伪造的 URL 子串

页面创建代码只检查 URL 是否包含 `workspace_manager`，便把 `expose_host_api` 设为真（[main.cpp:325](G:/ai/src/host/main.cpp:325)）；`overlay.page.create` 接收调用者指定的 URL，浏览标签也把用户输入的 URL 原样传入（[control_plane.cpp:404](G:/ai/src/core/control_plane.cpp:404)、[browser_workspace_controller.cpp:82](G:/ai/src/host/browser_workspace_controller.cpp:82)）。CEF renderer 给每个页面注入 `overlay.host.call`，浏览器侧只检查该创建时布尔值和主 Frame，随后直接执行任意控制面命令（[cef_runtime.cpp:118](G:/ai/src/host/cef_runtime.cpp:118)、[cef_runtime.cpp:353](G:/ai/src/host/cef_runtime.cpp:353)）。因此 URL 中带该子串的普通网页可取得管理权限；已授权管理页导航到其他来源后，权限也不会随来源变化而撤销。应以宿主内部标记的管理页身份授权，并对每次主 Frame 导航后的可信来源及允许命令重新校验；外部网页不能通过 URL 文本获得控制面权限。

### P2：独立窗口的 CEF popup 固定路由到桌面输出

popup 回调创建 View 时总是绑定 `desktop_output_id`（[main.cpp:395](G:/ai/src/host/main.cpp:395)、[main.cpp:412](G:/ai/src/host/main.cpp:412)），即使其父 Page 被 `overlay.page.attach` 放入独立窗口 Output。桌面输入桥已对 popup View 做坐标换算（[desktop_input_bridge.cpp:79](G:/ai/src/host/desktop_input_bridge.cpp:79)），但独立窗口鼠标路径最后仍直接按 Page 尺寸计算坐标（[native_output_manager.cpp:274](G:/ai/src/host/native_output_manager.cpp:274)）。旧规范“popup 绘制和输入未接入”已过时：桌面 Output 有部分实现；独立窗口 Output 仍存在绑定和坐标缺口。应让 popup 继承页面当前 Output，并共用 popup 坐标映射，另用真实 select/menu 页面验收。

### P1：每帧重复构建场景索引和矩阵

`RenderCore::render` 每帧从 `SceneSnapshot` 重建 node 哈希、可见性缓存、世界矩阵，并按 view 排序、重新生成所有顶点（[render_core.cpp:521](G:/ai/src/render/render_core.cpp:521)）。`Scene::pick` 也复制完整快照并重新建立相同索引（[scene.cpp:378](G:/ai/src/core/scene.cpp:378)）。在无场景变化、仅 CEF 内容更新的帧中仍重复执行。

不能直接以现有 `Scene::generation()` 作为派生缓存的唯一失效条件：每次 CEF 帧调用的 `Scene::update_surface` 也会递增它（[scene.cpp:147](G:/ai/src/core/scene.cpp:147)），即使节点和视图完全没变。应分离结构/变换 generation 与 Surface 内容 generation，让节点世界矩阵、可见性和排序结果只在前者变化时更新，渲染与输入共享不可变派生数据；纹理更新只使对应 Surface dirty。优化前需测量失效次数及缓存占用。

### P1：输入命中路径持有 DOM 锁时调用场景快照

`DesktopInputBridge::hit_test` 先取得场景 pick，再持有 `dom_regions_mutex_`；但 `page_for_view_locked` 在锁内再次调用 `scene().snapshot()`（[desktop_input_bridge.cpp:21](G:/ai/src/host/desktop_input_bridge.cpp:21)）。这会把完整场景复制放到鼠标命中热路径，并延长 DOM 锁持有时间。应在进入锁前准备 view→page 映射快照，或维护独立的 O(1) 映射，不要在锁内访问 Scene。

### P2：控制面 JSON 异常边界不一致

大量命令处理器直接 `json::parse`/`.at()`，由 `CommandRegistry` 或 TCP 层统一捕获；原生/脚本/CLI 不同入口的错误码和错误文本依赖外层捕获路径。需要统一参数解析包装，明确 `OVL_INVALID_ARGUMENT` 与 `OVL_INTERNAL_ERROR`，并避免把异常文本直接作为跨进程协议的稳定契约。

### P2：服务和操作记录无生命周期上限

`OperationManager` 的 `entries_` 完成后不清理（[operation_manager.cpp:33](G:/ai/src/core/operation_manager.cpp:33)），长期运行会持续增长；`ServiceManager` 停止后也保留 entry 和尾日志。应提供保留窗口/最大记录数、显式 purge 或按完成时间淘汰，并把容量和淘汰事件暴露给状态查询。

### P2：插件注册表损坏被启动路径静默降级为空

`PluginCatalog::set_root` 调用 `load_registry` 后丢弃错误（[plugin_catalog.cpp:79](G:/ai/src/core/plugin_catalog.cpp:79)）；解析失败时 `load_registry` 清空所有内存包记录（同文件 91-120）。宿主随后只对当前空列表调用 `restore`，看起来像没有安装包；若用户之后安装新包，`save_registry` 还会覆盖旧注册表。这与可恢复安装状态的目标不符。应让初始化错误到达宿主状态/CLI，禁止无提示覆盖损坏注册表，并提供备份/修复流程。

### P2：创建浏览标签在持久化失败时会遗留页面

`overlay.tab.create` 先创建并 detach CEF Page，后调用 `WorkspaceStore::create_tab`（[browser_workspace_controller.cpp:77](G:/ai/src/host/browser_workspace_controller.cpp:77)）。后者保存失败仍返回新的 tab 记录；即使以后改为返回失败，当前调用也没有页面创建的回滚分支。页面、工作区模型和磁盘状态不构成一个可恢复的事务。关闭/删除标签的路径也没有检查 `overlay.page.destroy` 返回值。应在操作失败时销毁刚创建的 Page，并为持久状态与运行时页面之间定义补偿/重建策略。

### P1：重复加载原生插件会留下悬空回调

`PluginManager::load` 在调用插件入口、允许其注册命令/输入回调之后才检查 ID 是否已加载（[plugin_manager.cpp:293](G:/ai/src/core/plugin_manager.cpp:293)、[plugin_manager.cpp:311](G:/ai/src/core/plugin_manager.cpp:311)）。若 ID 重复，分支仅调用插件的 `stop`，没有注销本次注册；临时 `Instance` 销毁后 DLL 卸载，而注册表可能仍持有它的函数指针。这与验收中“停止后命令撤销、DLL 可释放”的正常 stop 路径不同。初始化失败分支也先调用 `stop` 再撤销注册/等待在途回调（同文件 295-305），存在同类时序风险。应在入口调用前预留 ID，并让所有失败路径使用统一的闸门关闭、等待、注销、页面销毁、stop、卸载顺序。

### P1：原生插件注册句柄的所有权验证和并发边界不足

`unregister` 把不透明句柄直接解引用，仅比较 `record->manager`，没有确认句柄仍在**当前**实例的 `registrations` 中（[plugin_manager.cpp:406](G:/ai/src/core/plugin_manager.cpp:406)）。重复注销会访问已释放内存；同一 manager 下的插件可传入另一个插件的句柄并将其注销。`register_command`、`register_input` 还会直接修改 `Instance::registrations`，而 `stop` 在另一线程移动它（[plugin_manager.cpp:300](G:/ai/src/core/plugin_manager.cpp:300)、[plugin_manager.cpp:341](G:/ai/src/core/plugin_manager.cpp:341)、[plugin_manager.cpp:402](G:/ai/src/core/plugin_manager.cpp:402)），仅有 CallbackGate 的 accepting 检查不能使这些操作原子化。应使用实例所有权表与同步保护，并定义停止中的注册/注销行为。

### P2：插件 ABI 和包入口契约未闭合

命令注册只检查 `description->size`，未检查 `description->version`（[plugin_manager.cpp:376](G:/ai/src/core/plugin_manager.cpp:376)）；命令回调结果也不检查 `ovl_command_response.size/version`，且使用 `call_result.code` 而忽略 `response.code`（[plugin_manager.cpp:388](G:/ai/src/core/plugin_manager.cpp:388)）。这使 ABI 字段的语义不明确。`plugin.json` 的 `entry` 被直接拼入包路径并加载（[plugin_manager.cpp:244](G:/ai/src/core/plugin_manager.cpp:244)），没有限定为包内相对路径，也没有验证规范所要求的 ABI/平台/架构元数据。安装命令本身允许显式加载原生代码，因此路径越界是否为安全边界取决于包信任模型；但至少与“包内入口”契约不符，且会误加载包外文件。

### P2：DOM 区域同序时命中结果依赖容器遍历顺序

`compose_dom_regions` 遍历 `unordered_map` 中的 frame 并拼接区域（[cef_scene_state.cpp:5](G:/ai/src/host/cef_scene_state.cpp:5)）；桌面和原生窗口命中时对相同 `order` 使用 `>=` 覆盖上一个匹配（[desktop_input_bridge.cpp:50](G:/ai/src/host/desktop_input_bridge.cpp:50)、[native_output_manager.cpp:193](G:/ai/src/host/native_output_manager.cpp:193)）。不同 frame 中相同深度/局部 order 的区域重叠时，优先级由哈希表遍历决定，而非 DOM 堆叠顺序。应在采集时携带稳定的 frame/paint 顺序，组合成全局 z 序，再让命中和窗口操作共用同一规则。

### P1：脚本插件并发加载同一 ID 没有原子占位

`ScriptPluginManager::load` 在启动 Node 前检查 `instances_`，待最多 10 秒的 ready 等待结束后才 `emplace`，且不检查插入结果（[script_plugin_manager.cpp:204](G:/ai/src/core/script_plugin_manager.cpp:204)、[script_plugin_manager.cpp:253](G:/ai/src/core/script_plugin_manager.cpp:253)、[script_plugin_manager.cpp:274](G:/ai/src/core/script_plugin_manager.cpp:274)）。两个调用可同时通过前置检查，后者的进程/reader 不能成为受管理实例；代码仍报告加载成功。失败插入路径销毁含 joinable `std::thread` 的实例还可能触发 `std::terminate`。应在启动前为 ID 建立 loading 状态，并在任何失败路径完整停止进程、reader 和已注册资源。

### P1：脚本插件入口失败留下指向已销毁实例的注册回调

Node runner 的 `activate` 可在发送 `ready` 前通过 IPC 注册命令和输入，宿主 `handle_message` 会立即把捕获 `Instance&` 的回调放入全局注册表（[script_plugin_manager.cpp:364](G:/ai/src/core/script_plugin_manager.cpp:364)、[script_plugin_manager.cpp:379](G:/ai/src/core/script_plugin_manager.cpp:379)）。若其后收到 `fatal` 或 ready 超时，`load` 失败分支只终止进程、join reader、关闭句柄并销毁实例（[script_plugin_manager.cpp:253](G:/ai/src/core/script_plugin_manager.cpp:253)）；没有撤销已注册回调。后续命令/输入可能解引用失效的 `Instance&`，且 A10 的“入口失败清理”并未由现有正常启动测试证明。应把注册资源统一纳入失败回滚，并在销毁实例前关闭 callback gate、等待在途调用、注销命令和输入。

### P1：OperationManager 销毁在运行任务期间有自 join 风险

每个 `Entry` 自身持有 `std::jthread worker`，线程 lambda 又强引用同一个 `Entry`（[operation_manager.cpp:7](G:/ai/src/core/operation_manager.cpp:7)、[operation_manager.cpp:37](G:/ai/src/core/operation_manager.cpp:37)）。析构器仅请求停止，没有等待各 worker 结束（[operation_manager.cpp:27](G:/ai/src/core/operation_manager.cpp:27)）。若 manager 释放 map/临时引用时任务仍在运行，最后一个 `shared_ptr` 可能在线程 lambda 结束时释放；此时 `Entry` 的 `jthread` 在自己的线程上析构并尝试 join，导致终止进程。应在 manager 析构时从非 worker 线程请求停止并显式 join 全部线程，再释放 Entry；调度和取消也需要保证 worker 建立后再对外发布。

### P2：独立窗口尺寸变化会重建共享渲染器目标

`DirectCompositionOutput::resize` 先调用全局 `RenderCore::resize`，后者等待图形队列并重建 color/depth 资源（[direct_composition_output.cpp:108](G:/ai/src/platform/win32/direct_composition_output.cpp:108)、[render_core.cpp:323](G:/ai/src/render/render_core.cpp:323)）。独立窗口与桌面窗口共享同一 renderer；拖动独立窗口尺寸时，这个同步和资源重建会阻塞整条渲染循环，而 `begin_frame` 已能指定原生颜色目标。应将目标尺寸/深度资源按 Output 管理，或至少仅在当前容量不足时扩容，避免每次尺寸事件全局重建。需用 GPU 等待时间与 resize 次数验证收益。

### P2：静态场景仍持续执行完整帧路径

宿主循环每轮无条件取 Scene 快照、执行桌面和独立窗口的 render/present；可见页面每个外部帧间隔又调用 `cef.request_frame`（[main.cpp:577](G:/ai/src/host/main.cpp:577)、[main.cpp:583](G:/ai/src/host/main.cpp:583)、[main.cpp:612](G:/ai/src/host/main.cpp:612)）。`max_frame_rate` 只是上限，不是静态帧跳过机制。因此验收 F03“静态无变化时没有无意义地满速执行整个渲染图”尚未满足。应区分 Scene generation、CEF Surface generation、窗口尺寸/可见性和需要连续动画的页面；无 dirty 且无持续刷新需求时等待事件或降低帧率。前提是先补阶段耗时和实际 present 频率，避免影响页面动画和后台出帧契约。

## 基础浏览功能专项审计

这里按用户能否完成“打开、切换、导航、交互、关闭、重启后继续”的日常流程核对；代码没有证明的浏览器默认行为不算通过。

### P1：管理器初次打开不会显示已选标签

管理插件创建初始 `about:blank` 标签后只创建和 attach 管理页（[plugin.mts:4](G:/ai/plugins/workspace_manager/plugin.mts:4)）；管理页 `refresh()` 从存储选择 active tab，但没有执行 `api.attach`（[manager_controller.js:23](G:/ai/plugins/workspace_manager/manager_controller.js:23)）。启动恢复时各 Page 也被统一 detach（[browser_workspace_controller.cpp:26](G:/ai/src/host/browser_workspace_controller.cpp:26)）。因此首次显示管理器或重启后，UI 可以有选中标签而内容区域仍空白，直到用户再次点击标签。应由宿主在管理 Output 就绪后恢复并 attach 唯一 active Page，管理页只显示状态。

### P1：已有标签时管理界面没有新建标签操作

界面只渲染工作区、现有标签、关闭按钮和地址栏，没有新建标签按钮（[manager_views.js:29](G:/ai/plugins/workspace_manager/manager_views.js:29)）。控制器仅在 `activeTab` 不存在时通过地址栏调用 `createTab`；已有标签时地址栏会导航当前标签（[manager_controller.js:72](G:/ai/plugins/workspace_manager/manager_controller.js:72)）。控制面虽支持 `overlay.tab.create`，日常 UI 却无法在保留当前标签的同时再打开一个标签。应提供明确的新建标签命令与入口，支持空白页和当前输入 URL，并在创建成功后选中/显示新页。

### P1：网页内导航不更新标签 URL、标题及恢复状态

`BrowserWorkspaceController` 只在显式执行 `overlay.tab.navigate` 后调用 `WorkspaceStore::update_tab`（[browser_workspace_controller.cpp:107](G:/ai/src/host/browser_workspace_controller.cpp:107)）；CEF `Client` 没有 `CefDisplayHandler`/`CefLoadHandler` 的地址、标题和加载状态回调（[cef_runtime.cpp:291](G:/ai/src/host/cef_runtime.cpp:291)）。网页链接、重定向、history back/forward 后，标签记录和管理页地址栏仍是旧 URL，重启恢复到旧地址；标题也停留在创建时提供的值。应由页面导航回调更新运行时标签状态，明确提交/失败 URL 与持久化时点，并把标题、加载状态、导航能力推送给管理页。

### P1：关闭当前标签后候补标签不会显示

`WorkspaceStore::remove_tab` 会在被关闭的标签为 active 时选择剩余第一个标签（[workspace_store.cpp:82](G:/ai/src/core/workspace_store.cpp:82)、同文件 87 行）；管理页 `closeTab` 只调用关闭命令并 `refresh()`（[manager_controller.js:90](G:/ai/plugins/workspace_manager/manager_controller.js:90)）。`refresh()` 会更新 UI 选中项，但不会对候补 Page 调用 `api.attach`（同文件 23 行）；关闭命令也只销毁被关闭的 Page（[browser_workspace_controller.cpp:130](G:/ai/src/host/browser_workspace_controller.cpp:130)）。因此关掉当前页后，仍有标签的工作区也可能显示空白，直到手动再点候补标签。关闭当前页应在状态切换中显示候补 Page，并处理跨工作区当前显示页。

### P1：管理窗口改变尺寸后浏览页面仍按固定矩形显示

管理插件以固定 `1200x760` 创建窗口和管理 Page（[plugin.mts:10](G:/ai/plugins/workspace_manager/plugin.mts:10)）；浏览 Page 创建及 `attach` 固定为约 `948x672` 和 `x=252,y=88`（[manager_api.js:23](G:/ai/plugins/workspace_manager/manager_api.js:23)）。原生 Output resize 会识别并调整占满输出的管理 Page（[native_output_manager.cpp:131](G:/ai/src/host/native_output_manager.cpp:131)），但浏览 Page 不是全屏 Page；管理控制器也没有监听窗口尺寸变化、调用 `overlay.page.resize` 或重算 attach 矩形（[manager_controller.js:1](G:/ai/plugins/workspace_manager/manager_controller.js:1)）。CSS 工具栏和侧栏随管理 Page 视口伸缩，浏览 Page 仍停留在原矩形；较大窗口留下空白，较小窗口裁切内容和点击区域。应由 Output 尺寸变化驱动浏览 Page backing Surface 与 attach 矩形同步更新，并用多尺寸实测确认坐标映射。

### P2：网页鼠标双击始终被转发为单击

CEF 发送接口支持 `click_count`，但默认值为 1（[cef_runtime.h:66](G:/ai/include/overlay/cef_runtime.h:66)）；桌面桥和独立窗口鼠标路径在普通按键事件中调用 `send_mouse_click` 时均不传点击次数（[desktop_input_bridge.cpp:106](G:/ai/src/host/desktop_input_bridge.cpp:106)、[native_output_manager.cpp:309](G:/ai/src/host/native_output_manager.cpp:309)）。两个 Win32 消息分发器也都未处理 `WM_LBUTTONDBLCLK` 等双击消息（[overlay_window.cpp:130](G:/ai/src/platform/win32/overlay_window.cpp:130)、[surface_window.cpp:133](G:/ai/src/platform/win32/surface_window.cpp:133)）。网页依赖 `dblclick` 的控件和双击选词无法获得正确事件；应按 Win32 双击消息/时间距离维护 click count，且鼠标 down/up 保持一致，再核对三击选段。

### P2：浏览面板缺少错误和导航状态反馈

管理控制器把命令异常写进 `error` 状态（[manager_controller.js:48](G:/ai/plugins/workspace_manager/manager_controller.js:48)），但该状态只在插件/设置页面渲染；浏览页面和工具栏没有错误提示（[manager_views.js:31](G:/ai/plugins/workspace_manager/manager_views.js:31)）。后退/前进按钮始终可点，CEF 包装器只要找到 Browser 就返回成功，没有检查 `CanGoBack`/`CanGoForward`（[cef_runtime.cpp:721](G:/ai/src/host/cef_runtime.cpp:721)）。加载中、失败原因、页面崩溃与导航可用性也未进入浏览 UI。用户输入错误地址或命令失败时缺少可见反馈；应把 Page 加载/错误/历史状态纳入管理模型，浏览面板显示失败状态并禁用无效操作。

### P2：恢复全部标签时立即创建所有 CEF Browser

`restore_pages()` 遍历所有工作区、所有有 URL 的标签，并立即执行 `overlay.page.create`，然后 detach（[browser_workspace_controller.cpp:26](G:/ai/src/host/browser_workspace_controller.cpp:26)）；宿主在管理器加载前先执行该恢复（[main.cpp:538](G:/ai/src/host/main.cpp:538)）。因此启动时间和 CEF Browser/页面内存按保存标签总数增长，即使同一时刻只需显示一个标签；仅 `WasHidden` 不能回收已加载页面的全部成本。应先测每个标签的 Browser 创建时间、启动总时长、私有内存/显存和后台页面资源，再决定按需恢复、延迟加载及标签休眠策略，并保留页面状态语义。

### P1：异步创建前设置的隐藏状态不会应用到 Browser

`Client::set_visible` 在 `browser_` 尚不存在时也会更新 `visible_`，但无法调用 `WasHidden`；后续相同布尔值直接返回（[cef_runtime.cpp:438](G:/ai/src/host/cef_runtime.cpp:438)）。`OnAfterCreated` 只保存 Browser/ID，没有把当前 `visible_` 应用给 CEF（同文件 371 行）。宿主逐帧把没有可见 View 的 Page 标为隐藏（[main.cpp:584](G:/ai/src/host/main.cpp:584)），而恢复页面刚创建时就被 detach。因此若隐藏发生在异步创建完成前，该 Browser 建立后可能持续以 CEF 可见状态运行，直到经历一次显示再隐藏；应在 `OnAfterCreated` 应用已记录的可见状态，并把页面生命周期状态与 CEF 实际状态分别观测。

### 基础浏览能力核对表

| 操作 | 静态审计结论 | 后续验收重点 |
|---|---|---|
| 首次打开、恢复后继续浏览 | 已确认选中标签未 attach；恢复 URL 也可能过时 | 新用户、重启及多工作区恢复时首屏可见且地址正确 |
| 新建、切换、关闭标签 | 新建 UI 缺口、切换不互斥、关闭当前页不显示候补页均已确认 | 连续创建/切换/关闭，确认只有一页可见且焦点正确 |
| 输入地址、网页内跳转、后退/前进/刷新 | 命令入口存在；网页导航状态不同步，历史按钮无可用性状态 | 重定向、历史、加载失败、进程崩溃后的 URL/标题/提示 |
| 页面点击、键盘、滚轮 | 基础转发代码存在；双击缺失，输入法为已知缺口 | 拖拽、文本选择、快捷键、水平滚轮、不同 DPI 与 popup 坐标 |
| 改变窗口尺寸 | 全屏管理 Page 自动调整；浏览 Page 固定矩形缺口已确认 | 普通 resize、最大化、最小化恢复的画面和命中 |
| 网页 `target=_blank`/`window.open` | `Client` 提供 LifeSpanHandler，但没有 `OnBeforePopup` 路由或新标签登记（[cef_runtime.cpp:293](G:/ai/src/host/cef_runtime.cpp:293)）；CEF 默认行为未实测 | 新窗口去向、页面身份、关闭、宿主 API 隔离 |
| 下载、文件选择、剪贴板 | 未见 Download/Dialog 专项管理、状态 UI 或验收证据；不能据此断言 CEF 默认行为一定失败 | 下载路径/进度/取消、文件上传、复制粘贴与权限边界 |
| 登录态与站点数据 | 已设置 CEF cache path，但没有按 Session 建模的隔离/共享控制；旧 [B08](G:/ai/desktop-overlay-acceptance.md:119) 未有可重复验收 | Cookie/localStorage 跨重启、同/异 Session 行为、数据清理 |
| 页面缩放、查找、浏览历史列表 | 现有管理 UI/Tab 命令没有这些入口；原始规范没有逐项承诺完整 Chrome 功能 | 依据产品目标决定范围，并明确未支持项 |

## 与原始要求的差距

- 输入法缺陷是已知项：当前只有 `ImeSetComposition`/`ImeCommitText` 适配，透明非激活窗口没有完成 TSF 焦点、候选窗定位和系统 IME 端到端闭环；旧文档对此判断仍有效。
- 浏览/管理仍不足：标签切换非互斥显示；恢复页默认 detach 后没有统一的 active page 重建；管理页把固定的 `x/y/width/height` 写在 [manager_api.js:24](G:/ai/plugins/workspace_manager/manager_api.js:24)，输出尺寸或窗口布局变化时不会跟随；下载、剪贴板、跨输出 popup/select、会话恢复和页面关闭状态缺少完整管理与端到端验收。桌面 Output 的 popup Surface 和鼠标转发已有代码，不能沿用旧文档的“popup 全未实现”结论。
- 首版目标中的“保存会话和站点存储”不能仅由 `cache_path` 推断完成。当前普通页面和管理页使用的 request context、cookie/localStorage 持久化、隐私隔离策略没有在代码和验收中形成可重复证据。
- 插件拥有 Node 文件、进程、网络权限，规范已承认权限收敛未实现；这不是输入法问题，而是控制面可被插件任意扩大影响面的治理缺口，应进入正式能力矩阵。
- 原始 M1/M2 并未因 CEF 基础画面可见而完成：验收 [C05-C07](G:/ai/desktop-overlay-acceptance.md:130) 的多 pass/模糊/效果边界、[C12/C18/C21](G:/ai/desktop-overlay-acceptance.md:137) 的运行时渲染插件/Shader 重载/计算与渲染图依赖，在当前 `RenderCore` 和 ABI 中没有对应的通用注册与调度能力；[D12](G:/ai/desktop-overlay-acceptance.md:161) 的可查询可修改手势配置也未形成控制面闭环。它们应标为未实现，不应由基础面片合成或插件可注册命令推导为已完成。
- 验收 [A09-A12](G:/ai/desktop-overlay-acceptance.md:100) 涉及 ABI 拒绝、入口失败清理、资源所有权、卸载安全；当前插件生命周期问题使旧文档的正常流程测试不足以证明这些条目。验收 [F01-F05](G:/ai/desktop-overlay-acceptance.md:199) 的性能预算、空闲行为、资源趋势和长时稳定也缺证据，尤其 F03 可由主循环静态审计直接判为未满足。

## 性能测量设施（只补设施设计，不在本轮写探针）

当前已有帧阶段状态 `accepted/applied/ready/presented/failed` 和 EventBus 按订阅者查询的丢弃计数（[event_bus.cpp:73](G:/ai/src/core/event_bus.cpp:73)），但没有统一的阶段耗时、队列水位、CEF 丢帧和资源等待数据。建议补齐以下统一指标接口，再据数据优化：

1. `FrameTrace`：frame id、scene generation、主线程 drain 耗时、CEF pump、Scene snapshot、render CPU、GPU submit/present、sleep 等时间戳；保留最近 N 帧并可通过 `overlay.frame.stats` 查询 P50/P95/P99。
2. 队列计数：main-thread task queue 当前/峰值/拒绝数，Raw Input 队列深度/丢弃数，EventBus 每订阅者队列深度/丢弃数，ControlServer in-flight 请求数。
3. 场景计数：snapshot 次数与复制字节数、pick 调用耗时、world-matrix cache 命中率、可见 view 数、draw batch 数、顶点数、纹理等待次数。
4. CEF/资源计数：每 Page frame 请求/回调延迟、未消费帧、resize 次数、Surface generation、共享纹理导入等待和 GPU fence 等待；另记录页面创建到首帧、标签切换到可见帧、导航提交到首帧/完成的 P50/P95/P99、前后台 Page 数、CEF 私有内存和显存趋势。
5. 采样与开关：默认低开销计数器；高开销时间线按运行时采样率开启，避免把测量本身放进每帧同步点。数据应有固定上限、版本字段和导出格式，才能比较优化前后。

优化顺序应由这些数据决定：先消除每帧全场景派生重建和输入热路径的重复 snapshot，再处理 CEF page 索引和纹理等待，最后评估批次/顶点上传与 present pacing。没有基线时不应声称“零性能成本”或盲目增加缓存。

## 尚未证实、需要后续验证

- `ControlServer::stop` 关闭监听 socket 后才 join 接受线程，再 shutdown/join 客户端线程（[control_server.cpp:117](G:/ai/src/host/control_server.cpp:117)）。早期“客户端 recv 与 join 必然死锁”推论不成立；仍需验证跨线程关闭能稳定解除 Windows `accept`，以及并发 start/stop 时监听句柄和线程容器的同步边界。
- GPU lost、CEF renderer/GPU 重启、连续 resize 和跨输出恢复仍没有自动化证据。
- `ControlServer` 停止期间客户端阻塞命令、主线程队列关闭竞态需要并发测试。
- 插件目录 registry、workspace、runtime settings 的损坏恢复、磁盘满、权限拒绝和崩溃中断写入需要故障注入测试。
- popup/select、跨源 iframe、closed ShadowRoot、下载/剪贴板/站点会话需要真实 CEF 页面验收。

## 完整性与覆盖边界

本轮已对 77 个 `src/`、`include/`、`plugins/`、`tests/` 文件建立仓库级清单，阅读原始规范、验收、构建和捕获保护文档，并沿控制面、工作区、插件、脚本进程、CEF、输入、场景、渲染、Win32 输出和宿主主循环的关键调用链核对。这是关键路径审计，不代表 77 个文件均已逐行审阅，也不是 A-F 验收项逐条签收。以上“已确认问题”均有当前代码位置；旧文档中的正常构建/冒烟记录视为历史证据，不能替代当前并发、故障和性能结论。

审计**尚不能称为完整的逐项验收**：没有运行真实浏览器页面/GPU/多 DPI/多屏/长时负载，也没有执行故障注入或性能测量；这符合本轮只做静态代码审计的范围。静态层面仍未完成 A-F 每一项要求到代码和测试的逐条矩阵，也未逐行审阅全部 77 个文件与第三方 vendor 代码；通用命令和服务接口、CEF 资源恢复路径、插件包解压边界及平台捕获保护仍有依赖系统行为的结论，需要后续针对性验证。上述未验证项不等于已确认缺陷，也不应标为通过。

本轮仅审计和记录，没有新增脚本、探针或性能测量代码。
