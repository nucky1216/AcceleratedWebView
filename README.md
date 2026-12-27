# AcceleratedWebView (UE 5.3 GPU Shared-Texture WebView Plugin)

面向 **Unreal Engine 5.3 (Win64)** 的高性能跨进程 GPU 共享纹理 WebView 插件。参考 **UE 5.8 CEF 128 `OnAcceleratedPaint` 共享纹理架构** 及主流 Fab WebUI 透明穿透实践，彻底解决 4K 分辨率下传统 CPU `OnPaint` 读回导致的前端卡顿问题，同时支持全屏 UMG 网页透明区域零延迟鼠标穿透交互 UE 3D 场景。

---

## 核心特性

- **零拷贝 GPU 共享纹理（4K 60+ FPS）**：独立宿主进程运行 **CEF 128**（`OnAcceleratedPaint`），显存内整帧 `CopyResource` 至 D3D12 双缓冲共享纹理（4K `3840×2160` 实测拷贝 ~0.44 ms），UE 侧零 CPU 读回、零等待。
- **独立进程隔离（零修改 UE 5.3 源码）**：通过 `AcceleratedWebViewHost.exe` + `/DELAYLOAD:libcef.dll` 完全隔离 UE 5.3 内置 CEF 90，自带独立 `CefRunMessageLoop()` 与父进程 Watchdog 自动回收。
- **三大 Windows RHI 原生导入**：
  - **D3D12**：`ID3D12Device::OpenSharedHandle` + `ETextureCreateFlags::Shared`（已通过 `-d3ddebug` 零报错验证）
  - **D3D11**：`ID3D11Device1::OpenSharedResource1`
  - **Vulkan**：`PostConfigInit` 注册 `VK_KHR_external_memory_win32` + RHIThread 布局转换
- **零延迟全屏透明穿透（Alpha + CSS 双模态）**：
  - Host 侧 `RWStructuredBuffer<uint>` Compute Shader 直接将 1/8 降采样结果位打包为 1-bit Alpha 掩码（4K 仅 16 KB，实测 ~73 us），经双 Staging `DO_NOT_WAIT` + 16ms 静态帧冲刷异步写入共享内存；
  - 结合前端 CSS `pointer-events: none` / `data-ue-passthrough="true"` 探针与 Slate **双向拖拽锁存**（在前端控件拖拽/滚轮完全屏蔽 3D 场景，从透明 3D 场景拖拽扫过前端面板不抢焦）。
- **开箱即用 UMG 控件与蓝图节点**：
  - Palette 分类 `WebView` → 拖入 `Accelerated WebView (GPU Shared)` 全屏锚定，在 `Event Construct` 直接调用 `LoadURL` 即可（内置首帧 `PendingUrl` 缓存，无需 `Delay`）；
  - 支持目标帧率、鼠标穿透开关、Alpha 阈值、HitTest 模式、页面缩放、静音、右键菜单开关、键盘/滚轮开关、F12 DevTools、双向 JS 通信（`window.ue5(event, payload)` / `window.ue.send` / `window.ue.onMessage`）。

---

## 目录结构

```text
AcceleratedWebView/
├── AcceleratedWebView.uplugin                  # PostConfigInit (RHI) + Default (UMG/Slate)
├── Binaries/Win64/CEF128Host/
│   └── AcceleratedWebViewHost.exe              # 预编译独立 CEF 128 宿主可执行文件
├── Content/TestPages/overlay_demo.html         # 4K 透明穿透与双向 JS 通信测试页
├── Docs/
│   ├── 高性能共享纹理WebView插件设计方案.md       # 架构与跨进程共享纹理设计方案
│   └── 高性能共享纹理WebView插件问题排查与工程复盘.md # 9 类实机排错与防复发规范
└── Source/
    ├── AcceleratedWebViewCommon/               # 跨进程 IPC / 共享内存 POD 协议
    ├── AcceleratedWebViewRHI/                  # D3D12 / D3D11 / Vulkan 共享纹理导入与 UTexture
    ├── AcceleratedWebView/                     # Subsystem、Slate、UMG 控件、Settings 与自动化测试
    └── AcceleratedWebViewHost/                 # 纯 Win32 + D3D12/D3D11 + CEF 128 宿主源码与 BuildHost.ps1
```

---

## 快速接入指南

### 1. 准备 CEF 128 Runtime
插件默认自动定位以下任一路径中的 CEF 128 运行时（无需将 ~330 MB 二进制提交到仓库）：
1. 插件内置目录：`Plugins/AcceleratedWebView/Binaries/Win64/CEF128Runtime/`（打包分发推荐）；
2. 项目设置覆盖：`Project Settings → Plugins → Accelerated WebView → Custom Cef 128 Runtime Dir`；
3. 自动探测本机已安装的 UE 5.8 CEF 128 目录（如 `F:/UnrealEngine/UE_5.8/Engine/Binaries/ThirdParty/CEF3/Win64/128.4.13+...`）。

### 2. 在项目 `.uproject` 中启用插件
```json
{
  "Name": "AcceleratedWebView",
  "Enabled": true
}
```

### 3. 在全局 UMG 蓝图中使用
1. 在 UMG 设计器 Palette 搜索 **`Accelerated WebView`**，拖入 `CanvasPanel` 并设置为全屏锚定（`Anchors = Fullscreen`，Offsets 归零）。
2. 在事件图表中连接 **`Event Construct` → `LoadURL`**（**不要**连接 `Event Pre Construct`）。
3. 前端页面将透明背景与布局容器设为 `background: transparent; pointer-events: none;`，在可交互卡片上设置 `pointer-events: auto;` 即可自动实现透明穿透与控件防拖拽冲突。

### 4. 可选：重新编译独立宿主与运行自动化测试
```powershell
# 1) 重新编译 CEF 128 独立宿主（需本机存在 UE 5.8 CEF 128 SDK 与 MSVC）
powershell -NoProfile -ExecutionPolicy Bypass -File "Plugins/AcceleratedWebView/Source/AcceleratedWebViewHost/BuildHost.ps1"

# 2) 运行 DX12 + D3D Debug Layer 全套自动化回归（含 4K Resize 与 Alpha+CSS 命中探针）
& "<UE_5.3>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "<Project>.uproject" -d3d12 -d3ddebug -ExecCmds="Automation RunTests AcceleratedWebView.; Quit" -Unattended -NoSplash -NoSound -NoPause -Log
```

---

## 运行时调试 CVar

| CVar | 默认值 | 说明 |
| :--- | :--- | :--- |
| `awv.UseGpuSharedTexture` | `1` | `1`: GPU 共享纹理；`0`: 强制 CPU 共享内存回退（A/B 对比性能） |
| `awv.WebRenderScale` | `0.0` | `> 0` 时全局覆盖网页渲染分辨率缩放（如 `0.5` ~ `1.0`） |
| `awv.HitTestDebugOverlay` | `0` | `1`: 画面左上角叠绘实时 FPS / 拷贝微秒 / `UI BLOCK` vs `PASSTHROUGH` 状态条 |
| `awv.LogStats` | `0` | `1`: 周期输出宿主帧率与拷贝耗时至 Output Log |

---

## 技术文档与排错沉淀

- [技术设计方案](Docs/高性能共享纹理WebView插件设计方案.md)
- [问题排查与工程复盘](Docs/高性能共享纹理WebView插件问题排查与工程复盘.md)
