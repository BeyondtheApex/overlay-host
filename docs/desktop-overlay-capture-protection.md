# Windows 屏幕捕获保护调查与实现

调查日期：2026-09-28
目标系统：Windows 11 Pro for Workstations，25H2，OS build 26200.9457

## 结论摘要

本项目现在提供一个全局设置 `excludeFromCapture`。开启后，主 overlay、独立原生窗口、这些窗口的 DirectComposition 输出，以及 CEF DevTools 原生窗口都会应用两层保护：

1. HWND 层使用 `SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)`。
2. DirectComposition 使用 `DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY` 创建或重建最终 composition swap chain。

关闭设置时会恢复 `WDA_NONE` 和普通 swap chain。运行时切换失败会恢复已经修改的对象，并且只有持久化成功后才保留新设置。

这不是“绝对防录屏”。公开 Windows 捕获路径的行为仍应在目标系统、显卡驱动和具体捕获工具上实测；驱动级读取、进程注入、GPU 内存读取、摄像头拍摄以及页面自身主动截图不在保护范围内。

## 官方 API 调查

### `WDA_EXCLUDEFROMCAPTURE`

官方接口：

- [SetWindowDisplayAffinity](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowdisplayaffinity)

微软文档确认：

- 只接受当前进程拥有的顶层窗口。
- `WDA_EXCLUDEFROMCAPTURE` 使窗口继续显示在物理显示器上，但不出现在公开系统捕获结果中。
- Windows 10 版本 2004 引入该值。
- 只有 DWM composition 开启时才有效。
- 该机制不是 DRM，也不是对所有软件和硬件读取方式的安全保证。

因此它适合作为 HWND 层的补充保护，但不能单独作为 DDA 或 WGC 的逐 API 保证。

### `DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY`

官方接口：

- [DXGI_SWAP_CHAIN_FLAG](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_chain_flag)
- [CreateSwapChainForComposition](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgifactory2-createswapchainforcomposition)
- [Desktop Duplication API](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api)

微软文档明确描述 `DISPLAY_ONLY`：内容只能显示在本地显示器，不能通过远程访问或 DXGI Desktop Duplication API 访问，并用于防止 screen scraping。该标志也适用于 `CreateSwapChainForComposition` 创建的 composition swap chain。

所以对本项目的 DDA 防护，最终 DComp swap chain 使用 `DISPLAY_ONLY` 是最直接、文档依据最明确的实现。切换标志时，代码先等待 GPU、释放当前 native color target，再用 `ResizeBuffers` 重建同尺寸 buffer。

### Windows Graphics Capture（WGC）

相关官方文档：

- [Screen capture](https://learn.microsoft.com/en-us/windows/apps/develop/media-authoring-processing/screen-capture)
- [IDisplayGraphicsCaptureSession](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.idisplaygraphicscapturesession?view=winrt-26100)
- [SetWindowExclusionList](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.idisplaygraphicscapturesession.setwindowexclusionlist?view=winrt-26100)

`IDisplayGraphicsCaptureSession::SetWindowExclusionList` 是捕获方在创建显示器捕获会话后主动提供排除窗口列表的能力，不是目标程序可以全局强制设置的保护开关；当前 SDK IDL 仍标记为 experimental。微软没有给出“目标窗口设置某个公开属性后，所有 WGC 调用必然排除该窗口”的逐 API 绝对保证。

因此本项目对 WGC 的结论是：`WDA_EXCLUDEFROMCAPTURE` 通常应被系统捕获路径遵守，但必须在目标 Windows build、驱动和具体 WGC 工具上实测，不能仅凭文档宣称全面阻断。

### 未采用的名称

- `WCA_EXCLUDED_FROM_DDA`：当前 Windows SDK 10.0.26100.0、Windows metadata 和 Wine headers 中都没有公开受支持的符号或文档。不能猜测属性编号并调用 `SetWindowCompositionAttribute`。
- `DWMWA_EXCLUDED_FROM_PEEK`：这是任务栏 Peek/Aero Peek 相关属性，不是屏幕捕获保护。

## 当前项目输出结构

- 主 overlay：`OverlayWindow` HWND + `DirectCompositionOutput`。
- 独立窗口：`SurfaceWindow` HWND + `DirectCompositionOutput`，由 `NativeOutputManager` 管理。
- CEF 页面：windowless OSR，页面本身没有需要设置 affinity 的 HWND；最终画面进入上述 DComp 输出。
- CEF DevTools：使用 `CefWindowInfo::SetAsPopup` 创建额外顶层原生窗口，因此由 `CefRuntime` 在 `OnAfterCreated` 登记、在 `OnBeforeClose` 移除并应用同一 affinity 设置。

## 设置和运行时行为

设置文件：`data/settings.json`

```json
{
  "maxFrameRate": 60,
  "excludeFromCapture": false
}
```

管理插件通过 `overlay.settings.get` 和 `overlay.settings.update` 读写该选项。更新时会依次应用主窗口、主输出、独立窗口输出和 DevTools 窗口；任一步失败会回滚已经完成的运行时修改。持久化采用临时文件替换。

## 保护边界

当前实现不能承诺阻止：

- 摄像头或外部拍摄。
- 驱动级、内核级、进程注入或调试器读取。
- 直接读取 GPU 资源或绕过 DWM 的显示路径。
- CEF 页面自己调用截图、Canvas 导出或 DevTools 协议。
- 所有版本的 BitBlt、PrintWindow、第三方录屏工具；这些需要逐项实测。

## 建议验收矩阵

在目标系统上分别开启和关闭 `excludeFromCapture`，对主 overlay、独立管理窗口和 DevTools 执行：

- Windows Graphics Capture：窗口捕获、显示器捕获。
- DXGI Desktop Duplication：单显示器和虚拟桌面。
- BitBlt、PrintWindow 和系统截图工具。
- 实体显示器、虚拟显示器和多 DPI 环境。
- 运行时切换开关、创建新独立窗口、打开/关闭 DevTools。

验收时应记录捕获工具、Windows build、GPU 驱动版本和实际结果；“未捕获”只能作为该组合下的实测结果，不应泛化为绝对保证。
