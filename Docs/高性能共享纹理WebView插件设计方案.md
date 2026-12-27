# 高性能共享纹理 WebView 插件（AcceleratedWebView）技术设计方案

> **目标引擎**：Unreal Engine 5.3（兼容 D3D12 / D3D11 / Vulkan 三大 Windows RHI）  
> **参考蓝本**：UE 5.8 `WebBrowser` (`CEF 128.4.13` + `CEFWebBrowserWindowRHIHelper`)、UE 5.3 `TextureShare` (`VK_KHR_external_memory_win32`) 及 Fab 主流 WebUI 透明穿透实践。

---

## 1. 设计目标与核心痛点根治

| 痛点 | 传统 UE 5.3 / Fab 插件问题 | 本插件 (`AcceleratedWebView`) 解法 |
| :--- | :--- | :--- |
| **4K 卡顿与 CPU 读回阻塞** | 走 CPU `OnPaint`，4K 每帧 33.2 MB `ReadPixels` 堵塞 Chromium 帧池产生背压 | 启用 **CEF 128 `OnAcceleratedPaint` DXGI 双缓冲 GPU 共享纹理**，显存内整帧 `CopyResource`（4K ~0.1 ms），CPU 零拷贝 |
| **UE 5.3 编辑器 `libcef.dll` 冲突** | UE 5.3 主进程已加载 CEF 90，同进程无法再加载 CEF 128 | **独立守护宿主进程 `AcceleratedWebViewHost.exe`** 彻底进程隔离，零修改 UE 5.3 引擎源码；通过 `DuplicateHandle` 跨进程零拷贝共享 GPU 纹理 |
| **消息泵受 UE 帧率拖累** | 同进程 `external_message_pump` 依赖 UE Tick 频率 | 宿主进程运行原生独立 `CefRunMessageLoop()`，加载与 JS 速度完全对齐独立 Chrome |
| **项目 Vulkan RHI 兼容** | UE 5.8 原生 `CEFWebBrowserWindowRHIHelper` 仅支持 D3D11/D3D12 | 宿主统一创建 D3D12 `D3D12_HEAP_FLAG_SHARED` NT Handle 双缓冲，UE 侧分别用 **D3D12 `OpenSharedHandle`**、**D3D11 `OpenSharedResource1`** 与 **Vulkan `VK_KHR_external_memory_win32`** 三路径零拷贝导入 |
| **全屏 UMG 透明区域鼠标穿透** | Slate 矩形全拦截，异步查 JS 滞后一帧，原图查 Alpha 卡顿 | **GPU 1/8 降采样 `RWStructuredBuffer<uint>` 位打包 + `DO_NOT_WAIT` 异步双 Staging 回读（+16ms 静态帧冲刷）生成 1-bit Alpha 掩码**（4K 仅 16 KB）+ **前端 CSS `pointer-events: none` 实时同步**，Slate 侧 O(1) 同步判定返回 `FReply::Unhandled()` |
| **高回报率鼠标引发 4K 重绘雪崩** | 500~1000Hz `OnMouseMove` 全量灌入 Chromium | UE 侧对 `MouseMove` 做**帧内合并节流（Coalescing）**，点击/滚轮直发，同时支持 `WebRenderScale` 缩放与 `DeviceScaleFactor` |

---

## 2. 插件模块分层架构

```text
Plugins/AcceleratedWebView/
├── AcceleratedWebView.uplugin               # 双模块：AcceleratedWebViewRHI (PostConfigInit) + AcceleratedWebView (Default)
├── Content/TestPages/overlay_demo.html      # 4K 透明穿透与双向 JS 通信验证页
├── Binaries/Win64/CEF128Host/               # 独立宿主输出目录（隔离不污染 UE 主进程 DLL 搜索路径）
│   └── AcceleratedWebViewHost.exe           # /DELAYLOAD:libcef.dll，按需加载 UE 5.8 或打包后的 CEF 128 Runtime
└── Source/
    ├── AcceleratedWebViewCommon/            # Header-only 跨进程共享 IPC/共享内存 POD 协议（UE 与 Host 共用）
    ├── AcceleratedWebViewRHI/               # [PostConfigInit] Vulkan 扩展注册 + D3D12/D3D11/Vulkan 共享纹理导入 + UAcceleratedWebViewTexture
    ├── AcceleratedWebView/                  # [Default] UEngineSubsystem 宿主管理 + SAcceleratedWebView + UAcceleratedWebView + Settings + 自动化测试
    └── AcceleratedWebViewHost/              # 纯 Win32 + D3D12/D3D11 + CEF 128 宿主工程与一键构建脚本 BuildHost.ps1
```

---

## 3. 跨进程共享纹理与同步数据流

```mermaid
flowchart LR
    subgraph Host["AcceleratedWebViewHost.exe (独立进程 · CEF 128)"]
        CEF["Chromium 128 GPU 进程\n(--use-angle=d3d11 --use-adapter-luid)"]
        OAP["OnAcceleratedPaint\n(NT Shared Handle)"]
        D11["辅助 ID3D11Device1\n整帧 CopyResource → BackBuffer\n+ 1/8 Compute/PS Alpha 降采样"]
        D12["D3D12 双缓冲池\nSlot 0 / Slot 1 (BGRA8)\nD3D12_HEAP_FLAG_SHARED"]
        STG["双 Staging Buffer\nDO_NOT_WAIT 异步读回\n1-bit Alpha Bitmask"]
        V8["Renderer 进程 V8 Bridge\nwindow.ue5() + pointer-events 实时探测"]
        CEF --> OAP --> D11
        D11 --> D12
        D11 --> STG
    end

    subgraph IPC["Win32 命名共享内存 + 命名管道"]
        SHM["SharedHeader (原子 FrameSeq / ActiveSlot)\n+ 1-bit Alpha Bitmask (<=64KB)\n+ CursorCssHitState\n+ 软件回退 FrameBuffer (兜底)"]
        PIPE["全双工 NamedPipe\n输入事件 / Resize / URL / JS 消息 / Handle 握手"]
    end

    subgraph UE["UE 5.3 主进程 (GameThread / RenderThread)"]
        RHI["FAcceleratedWebViewSharedTextureBridge\nD3D12: OpenSharedHandle\nD3D11: OpenSharedResource1\nVulkan: VK_KHR_external_memory_win32"]
        TEX["UAcceleratedWebViewTexture\n(FTextureResource 原子切换 Slot 0/1)"]
        SLATE["SAcceleratedWebView (Slate)\nO(1) 同步 Alpha+CSS 透明穿透\nMouseMove 帧内合并节流"]
        UMG["UAcceleratedWebView (UMG 全屏控件)\n蓝图 API / 性能统计 / CVar"]
        RHI --> TEX --> SLATE --> UMG
    end

    D12 -- "DuplicateHandle 一次性跨进程句柄传递" --> RHI
    STG --> SHM
    V8 --> SHM
    SHM -- "O(1) 零阻塞读取" --> SLATE
    SLATE <--> PIPE <--> Host
```

### 3.1 关键细节保证
1. **整帧拷贝 + 双缓冲交换**：宿主进程永远写入非活动槽位 `WriteSlot = 1 - ActiveSlot`，调用 `CopyResource` 整帧拷完后经 `D3D11_QUERY_EVENT` 确保 GPU 写入完成后，才执行 `InterlockedExchange(&Header->ActiveSlot, WriteSlot)` 与 `InterlockedIncrement64(&Header->FrameSeq)`。UE 侧只采样 `ActiveSlot`，**彻底消灭双缓冲脏区闪烁与读写撕裂，且 UE 侧 0 等待**。
2. **Vulkan 外部显存导入回退防线**：`AcceleratedWebViewRHI` 在 `PostConfigInit` 注入 `VK_KHR_external_memory_win32`；创建视图时通过 `vkGetPhysicalDeviceImageFormatProperties2` 检测 `VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT` 是否具备 `VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT`。若当前显卡驱动支持则走零拷贝 `VkImage` 导入；若老旧驱动不支持则自动无感降级到宿主共享内存软件回退通道并打印清晰诊断日志，绝不黑屏或崩溃。
3. **父进程看门狗（Watchdog）**：宿主启动时通过 `--parent-pid` 监视 UE 进程句柄，UE 关闭或崩溃时宿主立即清理 CEF 并终止所有子进程，杜绝残留僵尸进程。
4. **透明穿透优先级规则（`AlphaAndCssHybrid`）**：
   - 前端注入极轻量 V8 桥接脚本：在鼠标移动或界面布局变更时自动查询 `document.elementFromPoint(cssX, cssY)` 的 `getComputedStyle(el).pointerEvents` 与 `data-ue-passthrough` 属性，并实时写入共享内存 `CssHitResult`（`Unknown` / `Passthrough` / `Interactive`）；
   - Slate 收到鼠标事件时先做 `O(1)` 同步查表：
     - 若前端显式标记当前坐标为 `Passthrough`（`pointer-events: none` / `data-ue-passthrough="true"` 且命中根背景）→ **强制穿透**（即使该处有半透明暗角遮罩！）；
     - 否则查 1/8 降采样 Alpha 位图：`AlphaBit == 0`（透明）→ **穿透返回 `FReply::Unhandled()`**；`AlphaBit == 1`（不透明 UI）→ **消费事件并转发给 CEF**。
   - **拖拽状态锁存（Drag Latch）**：鼠标按下在 UI 上时捕获鼠标直至松开（拖动网页滑块/选中文字时滑出边界不中断）；鼠标按下在透明区时绝不捕获鼠标，拖拽旋转 UE 3D 镜头时即使鼠标扫过网页按钮也不会中途抢走输入！

---

## 4. 性能可观测与 CVar 运行时开关

| CVar / 埋点 | 默认值 | 用途 |
| :--- | :--- | :--- |
| `awv.UseGpuSharedTexture` | `1` | `1`: 开启 GPU 共享纹理；`0`: 强制走共享内存 CPU 回退路径（方便 A/B 对比帧率与耗时） |
| `awv.WebRenderScale` | `1.0` | 全局覆盖渲染分辨率缩放系数（例如 4K 下设为 `0.5`~`1.0` 对比） |
| `awv.HitTestDebugOverlay` | `0` | `1`: 在 Slate 画面叠绘当前 Alpha 穿透状态与实时统计 HUD |
| `awv.LogStats` | `0` | `1`: 每秒输出宿主 FPS、GPU 拷贝微秒、RHI 模式、Alpha 掩码尺寸到日志 |
| `TRACE_CPUPROFILER_EVENT_SCOPE` | — | 覆盖 `AWV_TickView`、`AWV_SyncSharedFrame`、`AWV_ImportSharedTexture`、`AWV_HitTest` 供 Unreal Insights 采样 |

---

## 5. 研发踩坑记录与本地测试环境

- **问题排查与工程复盘（必读）**：研发及 DX12/Vulkan/UMG 编辑器实机调试中遇到的 8 类典型问题（4K 背压、CEF 90/128 冲突、`AlphaSeq=0`、Vulkan `nvoglv64` 崩溃、DX12 `r.OIT.SortedPixels` GPU Hang、D3D12 `TexCreate_Shared` 状态错位与 `BlockUntilGPUIdle` 线程规范、UMG 设计器跨窗口输入断言、蓝图接线规范）均已沉淀至：[高性能共享纹理WebView插件问题排查与工程复盘.md](./高性能共享纹理WebView插件问题排查与工程复盘.md)。
- **本地数字孪生前端测试页**：位于 `WebFrontend/DigitalTwinDashboard/`（启动 `StartDashboardServer.bat` 或 `server.py` 监听 `http://127.0.0.1:8088/`）。
