# 高性能共享纹理 WebView 插件（AcceleratedWebView）问题排查与工程复盘

> **适用范围**：UE 5.3 独立插件 `Plugins/AcceleratedWebView`（CEF 128 跨进程 GPU 共享纹理 + 全屏 UMG 透明穿透）及本地数字孪生前端测试环境。  
> **关联设计文档**：[高性能共享纹理WebView插件设计方案.md](./高性能共享纹理WebView插件设计方案.md)  
> **最后更新**：2026-12-27

---

## 0. 问题总览索引

| 编号 | 类别 | 症状关键词 | 状态 | 影响范围 |
| :--- | :--- | :--- | :--- | :--- |
| **#1** | 性能架构 | 4K 下 `stat fps` 80+ 但内嵌网页卡顿、脏区提交取舍 | 已根治 | 架构基线 |
| **#2** | 进程与编译 | UE 5.3 CEF 90 与 CEF 128 冲突、NamedPipe 并发死锁、MSVC 宏冲突 | 已解决 | Host / 插件构建 |
| **#3** | 透明穿透 | 1/8 Alpha 掩码 `AlphaSeq=0`（`R8_UNORM` UAV 与静态帧不冲刷） | 已解决 | Host GPU 管线 |
| **#4** | Vulkan RHI | PIE 启动崩溃：`nvoglv64.dll` `EXCEPTION_ACCESS_VIOLATION` (`RHIThread`) | 已修复，待实机复验 | Vulkan PIE |
| **#5** | DX12 渲染配置 | DX12 下 PIE 数秒后弹窗 `DXGI_ERROR_DEVICE_HUNG`（`OITCombine` 超时） | 已解决 | 项目 DX12 环境 |
| **#6** | DX12 RHI 桥接 | 共享纹理漏 `TexCreate_Shared` 状态错位；`EnqueueLambda` 内调 `RHIBlockUntilGPUIdle` | 已解决（`-d3ddebug` 零错） | D3D12 / D3D11 RHI |
| **#7** | Slate / 编辑器 | 打开 UMG 设计器崩溃 `Assertion failed: IsValid() [SharedPointer.h:1077]` | 已解决 | 编辑器多窗口 / PIE |
| **#8** | 蓝图与测试接线 | `WBP_HUDTest` 与关卡既有 HUD 重叠、`Event Pre Construct` 误触发、首帧 `LoadURL` 竞态 | 已解决 / 有规范 | 蓝图集成与测试 |
| **#9** | 输入穿透 / 拖拽 | 在前端面板上拖拽鼠标仍拖动 UE 3D 场景（祖先 `data-ue-passthrough` 误伤 + 拖拽/滚轮漏传） | 已解决（含回归用例） | Host JS 探针 + Slate 输入 |
| **#10** | 输入法 / IME | 跨项目接入前端输入框缺少 Slate IME（中文候选框定位与组合上屏） | 已解决（DX12 + Vulkan 实测通过） | Slate `ITextInputMethodContext` + Host IPC |
| **#11** | 交互跟手度 | 鼠标依次划过前端选项时 Tooltip 切换延迟不跟手（强制重排 + 憋帧 + 队列堆积） | 已解决（DX12 + Vulkan 实测通过） | Host JS 探针 + Pipe 合并 + Slate 刷新 |

---

## 1. 性能与架构疑难

### 问题 #1：4K 分辨率下 UE `stat fps` 跑在 80+ FPS，但内嵌前端加载与鼠标交互极度卡顿

- **现象**：
  - 同一个前端页面在 Chrome 中极度流畅，在 UE 1920×1080 下也较流畅；一旦将 UE 视口提升到 3840×2160（4K），网页加载、动画、按钮响应与鼠标拖动明显卡顿，但 UE 控制台 `stat fps` 仍显示 80+ FPS。
- **根本原因**：
  1. **CPU `OnPaint` 读回造成 Chromium 帧池背压**：UE 5.3 原生 `WebBrowser`（CEF 90，硬编码 `CanSupportAcceleratedPaint() == false`）与多数 Fab 插件未开启共享纹理，每帧需将 4K 图像（`3840 × 2160 × 4 ≈ 33.2 MB/帧`）从 GPU 读回 CPU 再上传 UE 纹理。Chromium 内部 OSR 合成器队列深度有限，读回跟不上时直接产生**背压（Backpressure）**，拖死网页自身的布局、渲染与输入处理；而 UE 主循环并未被阻塞，继续重绘旧纹理，所以 `stat fps` 表面仍显示 80+ FPS。
  2. **高回报率鼠标事件雪崩**：500–1000 Hz 的 `OnMouseMove` 在 4K 全屏下未经合并直接灌入 Chromium，触发频繁的 Hit-Test 与重绘。
  3. **脏区提交的取舍误区**：在已实现 GPU 共享纹理后，整帧显存内 `CopyResource`（4K 实测仅 `~0.44 ms`）开销极低，且可彻底避免双缓冲（Slot 0/1）下的脏区历史不一致与画面闪烁，因此**不需要**在共享纹理拷贝阶段做复杂脏区管理，真正需要做的是双缓冲原子翻转与 1/8 降采样 Alpha 位图异步回读。
- **解决方案**：
  - 采用独立宿主进程接入 **CEF 128 `OnAcceleratedPaint`**，显存内整帧 `CopyResource` 到 D3D12 共享双缓冲；
  - UE Slate 侧对 `OnMouseMove` 做**每帧合并（Coalescing）**（每 UE 帧最多向 Chromium 发 1 次移动包，点击/滚轮直发）。
- **验证数据**（RTX 3060 Ti，DX12，加载本地数字孪生前端）：
  - 4K (`3840×2160`) 实测 `CopyUs = 440 us`（0.44 ms）、`AlphaUs = 73 us`（0.073 ms）。

---

## 2. 跨进程架构、构建与 IPC 问题

### 问题 #2：UE 5.3 主进程 `libcef.dll` 冲突、Win32 NamedPipe 死锁及平台宏冲突

- **现象与隐患**：
  1. UE 5.3 编辑器启动时自带并加载 CEF 90 的 `libcef.dll`，若在同进程加载 UE 5.8 的 CEF 128 SDK 会直接 DLL 版本冲突崩溃。
  2. 初期 Win32 NamedPipe 使用默认同步句柄，当 UE/Host 各自用独立读线程与写线程同时调用 `ReadFile` / `WriteFile` 时，Win32 同步管道会按句柄串行化 I/O，导致读写互等死锁。
  3. UE `HideWindowsPlatformTypes.h` 会 `#undef TRUE` / `#undef FALSE`，直接写 Win32 `TRUE`/`FALSE` 引发编译错误；`GetProcAddress` 强转 `PFN_vkGetInstanceProcAddr` 触发 MSVC `C4191` 警告。
  4. CEF `base::BindOnce` 不接受带捕获的 lambda；`std::min` 与 `volatile uint32_t` 混用导致模板推导失败。
- **解决方案**：
  - **进程隔离**：将 CEF 128 放入独立守护进程 `Binaries/Win64/CEF128Host/AcceleratedWebViewHost.exe`（仓库 100% 纯源码，通过 GitHub Release + `Scripts/SetupCefRuntime.ps1` 下载或 `BuildHost.ps1` 源码编译生成），通过 `/DELAYLOAD:libcef.dll` + 启动时 `SetDllDirectoryW` 加载 CEF 128 Runtime，并通过 `--parent-pid` 看门狗确保 UE 退出时自动清理全部子进程。
  - **全双工异步管道**：UE 侧（[AcceleratedWebViewHostClient.cpp](../Source/AcceleratedWebView/Private/AcceleratedWebViewHostClient.cpp)）与 Host 侧（[HostMain.cpp](../Source/AcceleratedWebViewHost/HostMain.cpp)）均改为 `FILE_FLAG_OVERLAPPED`，读写线程各自持有独立 `OVERLAPPED` 事件。
  - **源码清理**：UE 模块中 Win32 布尔参数用 `1`/`0`，函数指针强转经 `void*` 中转，Host 延迟回调改用成员函数 `FlushPendingAlphaOnUiThread`。

---

## 3. GPU 透明穿透管线问题

### 问题 #3：1/8 Alpha 降采样掩码长期为 `AlphaSeq=0`，导致透明穿透失效

- **现象**：
  - 自动化测试 `HostSharedTextureAndAlphaMask` 中，GPU 共享纹理帧已正常到达（`AccelFrames >= 1`），但 `AlphaSeq=0`、`OpaqueBits=0`，透明/不透明命中判定全错。
- **根本原因**：
  1. **Typed UAV 格式兼容性**：初版 Compute Shader 输出 `RWTexture2D<unorm float>`（`R8_UNORM` Typed UAV），部分驱动或跨资源 SRV 绑定下未能正常写入。
  2. **静态首帧页面的 1 帧滞后读回死角**：为避免 GPU Stall，Staging Buffer 使用双缓冲 + `D3D11_MAP_FLAG_DO_NOT_WAIT` 读取**上一帧**的拷贝结果。对于渲染完首帧即完全静止的测试页，没有第 2 帧 `OnAcceleratedPaint` 进来触发 `Map`，导致首帧的 Alpha 掩码一直停留在 Staging Buffer 未被冲刷到共享内存。
- **解决方案**：
  - 在 [HostGpuBridge.cpp](../Source/AcceleratedWebViewHost/HostGpuBridge.cpp) 中将 Compute Shader 升级为 D3D11.0 100% 强制支持的 **`RWStructuredBuffer<uint>`**，每个线程直接把横向 32 个 `8×8` tile 打包进 1 个 `uint32`（4K 全屏位图仅 16 KB，彻底取消 CPU 打包循环），并增加 `SourceTex` 瞬时 SRV 回退。
  - 在 [HostCefClient.cpp](../Source/AcceleratedWebViewHost/HostCefClient.cpp) 中，若本次非阻塞回读未就绪，则在 CEF UI 线程上投递 `16ms` 延迟任务 `FlushPendingAlphaOnUiThread` 自动完成冲刷。
- **验证结果**：
  - 640×360 半透明测试页精确命中 `OpaqueBits = 1800 / 3600`（50% 严格匹配），数字孪生三栏页面精确通过 `LeftOpaque=1 / CenterTransparent=1 / RightOpaque=1`。

---

## 4. RHI 跨 API 渲染崩溃问题

### 问题 #4：Vulkan RHI 下进入 PIE 崩溃（`nvoglv64.dll` 空/非法地址读取）

- **现象**：
  - 项目处于 `DefaultGraphicsRHI_Vulkan` 时，在编辑器启动 PIE 加载 WebView 瞬间触发崩溃：
    ```text
    Unhandled Exception: EXCEPTION_ACCESS_VIOLATION reading address 0xffffffffffffffff
    nvoglv64
    UnrealEditor_VulkanRHI
    UnrealEditor_RHI
    ```
- **根本原因**：
  1. **RenderThread 越权操作 `ActiveCmdBuffer`**：在 [AcceleratedWebViewRHIBridge.cpp](../Source/AcceleratedWebViewRHI/Private/AcceleratedWebViewRHIBridge.cpp) 导入外部 `VkImage` 时，直接在 RenderThread 调用了 `VkRHI->RHISetImageLayout(...)`。UE 5.3 的 `FVulkanDynamicRHI::RHISetImageLayout` 直接写入当前 `ActiveCmdBuffer`，当 `RHIThread` 正在并发录制渲染通道（RenderPass）命令时，跨线程写命令缓冲直接导致 NVIDIA Vulkan 驱动（`nvoglv64.dll`）访问非法指针崩溃。
  2. **Resize 时原生 `VkImage` / `VkDeviceMemory` 提前销毁**：视口首次从默认 `1280×720` Resize 到实际 PIE 分辨率时，旧 `VkImage` 在 `RHIThread` / GPU 仍引用对应 `VkImageView` 时即被 `vkDestroyImage` / `vkFreeMemory` 销毁。
- **解决方案**：
  - 将 Vulkan 布局转换改为经 `RHICmdList.EnqueueLambda(...)` 投递到 **RHIThread**，改调专用上传通道 `VkRHI->RHISetUploadImageLayout(...)` + `VkRHI->RHISubmitUploadCommandBuffer()`，避免污染主图形 RenderPass。
  - Resize/销毁前先将纹理引用切回 `PlaceholderTextureRHI`，再完整排空 RHIThread 与 GPU 后才销毁底层 `VkImage` 与 `VkDeviceMemory`。
- **当前状态**：
  - 修复已合入代码并通过离线编译；因研发优先级调整为**优先完成 DX12 实机验收**，Vulkan 实机 PIE 复验列为**后移待验证项**。

---

### 问题 #5：切回 DX12 后进入 PIE 数秒弹出 `GPU发生崩溃，或D3D设备已移除`（`DXGI_ERROR_DEVICE_HUNG`）

- **现象**：
  - 将项目切换为 `DefaultGraphicsRHI_DX12` 后，进入 `L_Zoo_01` PIE，WebView 正常启动并导入 `Gen=1` (`1280×720`) 后约 5 秒弹出系统错误弹窗「GPU发生崩溃，或D3D设备已移除」。
- **日志与源码铁证**（`Saved/Logs/Project_HP_Traffic_Control-backup-2026.12.27-12.49.23.log`）：
  - 错误信息：`CurrentQueue.Fence.D3DFence->GetCompletedValue() failed at D3D12Submission.cpp:980 with error DXGI_ERROR_DEVICE_REMOVED with Reason: DXGI_ERROR_DEVICE_HUNG`（3D Queue 单 Payload 超时 `5.000000s` 触发 Windows TDR）。
  - GPU Breadcrumb & DRED 明确停在：
    - `Op 14: Translucency(AfterDOF Parallel) 1841x809 - LAST COMPLETED`
    - **`Op 16: Translucency::OITCombine(SeparateTransluency)` [Active / 挂死点]**
    - **`SlateUI`（WebView 绘制层）状态为 `[Not started]`**，且 **`DRED: No PageFault data`**（排除共享纹理野指针/页错误）。
  - 显存飙升至 `5121.31 MB / 7256.00 MB`（RTX 3060 Ti 8GB），大量显存被 4× 分辨率 `3688×1624` 的 `OIT.SampleColor / SampleTrans / SampleDepth` 占用。
  - **为何此前 Vulkan 没崩、切 DX12 才崩**：核查 UE 5.3 引擎配置文件证实：
    - `F:\UnrealEngine\UE_5.3\Engine\Config\VulkanPC\DataDrivenPlatformInfo.ini`：`VULKAN_SM5 / VULKAN_SM6` 均硬编码 **`bSupportsROV=false`、`bSupportsOIT=false`**；
    - `F:\UnrealEngine\UE_5.3\Engine\Config\Windows\DataDrivenPlatformInfo.ini`：`PCD3D_SM6` 为 **`bSupportsROV=true`、`bSupportsOIT=true`**。
    - 项目原有 `Config/DefaultEngine.ini` 第 34 行开启了实验性配置 `r.OIT.SortedPixels=True`，在 Vulkan 下一直处于静默休眠状态，切换至 DX12 后突然激活并在 `L_Zoo_01` 触发 UE 5.3 经典 `OITCombine` GPU Hang。
- **解决方案**：
  - 在 `Config/DefaultEngine.ini#L33-L35` 中将 `r.OIT.SortedPixels` 设为 `False`（恢复与此前 Vulkan 下一致的半透明渲染管线，立省数百 MB 显存并消除 DX12 OIT GPU Hang）。

---

### 问题 #6：DX12 共享纹理初始资源状态错位与 RHIThread 调 `RHIBlockUntilGPUIdle` 隐患

- **现象与审计发现**（排查问题 #5 时深度审计 UE 5.3 `D3D12RHI` 源码发现的 2 处底层隐患）：
  1. **漏传 `ETextureCreateFlags::Shared` 导致状态追踪错位**：
     - UE 5.3 `D3D12Texture.cpp:2775`：`const D3D12_RESOURCE_STATES DestinationState = Type.GetOptimalInitialState(ERHIAccess::Unknown, !EnumHasAnyFlags(TexCreateFlags, TexCreate_Shared));`
     - Host 创建的共享纹理带有 `D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS` 且跨设备初始态为 `D3D12_RESOURCE_STATE_COMMON`。
     - 插件此前仅传 `ShaderResource | SRGB` 未传 `Shared`，导致 UE D3D12RHI 误将初始状态标记为 `D3D12_RESOURCE_STATE_RENDER_TARGET`，在首次采样时发出错误的 `RENDER_TARGET -> PIXEL_SHADER_RESOURCE` Barrier。
  2. **在 `EnqueueLambda`（RHIThread）内调 `RHIBlockUntilGPUIdle()` 不合规**：
     - UE 5.3 `RHICommandList.h:4555` 官方实现 `FRHICommandListImmediate::BlockUntilGPUIdle()` 是在 **RenderThread** 上先执行 `ImmediateFlush(EImmediateFlushType::FlushRHIThread)`，再调用 `GDynamicRHI->RHIBlockUntilGPUIdle()`。
     - 此前将其包裹进 `RHICmdList.EnqueueLambda` 放到 `RHIThread` 执行，在 DX12 多队列提交（`FD3D12Device::BlockUntilIdle`）下存在与 RHI 提交线程冲突的风险。
- **解决方案**：
  - 在 [AcceleratedWebViewRHIBridge.cpp](../Source/AcceleratedWebViewRHI/Private/AcceleratedWebViewRHIBridge.cpp#L252-L291) 中，为 D3D12 与 D3D11 的 `RHICreateTexture2DFromResource` 补齐 `ETextureCreateFlags::Shared`。
  - 在 [AcceleratedWebViewRHIBridge.cpp](../Source/AcceleratedWebViewRHI/Private/AcceleratedWebViewRHIBridge.cpp#L498-L506) 中，将 `ReleaseImportedSlots_RenderThread` 改为在 RenderThread 严格执行三步排空：
    ```cpp
    RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
    RHICmdList.BlockUntilGPUIdle();
    RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
    ```
- **验证结果**：
  - 使用独立进程 `UnrealEditor-Cmd.exe -d3d12 -d3ddebug` 运行全套 3 个 `AcceleratedWebView.` 自动化用例（含 1080p → 2K → 4K → 720p 连续 Resize），**`EXIT CODE: 0`**，且 **D3D12 Debug Validation Layer 对插件共享纹理导入/状态切换/释放全程零 Error、零 Warning**。

---

## 5. 编辑器交互与蓝图集成问题

### 问题 #7：PIE 运行期间操作 UMG 设计器触发编辑器断言崩溃

- **现象**：
  - 在 PIE 运行或刚退出前后，切换并操作 `WBP_HUDTest` UMG 设计器时崩溃：
    ```text
    Assertion failed: IsValid() [File:...\Core\Public\Templates\SharedPointer.h] [Line: 1077]
    UnrealEditor_UMGEditor
    UnrealEditor_Slate
    ```
- **根本原因**：
  1. `SAcceleratedWebView` 注册的全局 `FAwvInputPreProcessor`（`IInputProcessor`）在 `HandleMouseMoveEvent` / `HandleMouseButtonDownEvent` 中未校验当前鼠标下方的顶层 `SWindow` 是否属于该 WebView 所在窗口，也未跳过拖拽状态（`IsDragDropping()`）。当后台 PIE 窗口仍挂着 `SAcceleratedWebView` 时，前台 UMG 设计器里的点击/拖拽操作会被其跨窗口拦截并改写状态，触发 `UMGEditor` 空指针断言。
  2. 用户测试蓝图 `WBP_HUDTest` 将 `Event Pre Construct` 也连到了 `Delay → LoadURL`，导致 UMG 设计期预览也触发了初始化路径。
- **解决方案**：
  - 在 [SAcceleratedWebView.cpp](../Source/AcceleratedWebView/Private/SAcceleratedWebView.cpp#L350-L386) 中新增 `IsPointerTargetingThisWebViewWindow()` 四重门禁：
    1. 校验 `GFrameCounter <= LastPaintFrameCounter + 2`（已隐藏或未绘制的页签直接忽略）；
    2. 校验 `!SlateApp.IsDragDropping()`（绝不干扰 UMG 设计器或编辑器拖拽）；
    3. 记录 `OnPaint` 时的 `CachedOwnerWindow`；
    4. 通过 `SlateApp.LocateWindowUnderMouse(...)` 确认鼠标正下方的最顶层交互窗口正是本 WebView 所属 `SWindow`。
  - 蓝图接入规范：严禁将 `Event Pre Construct` 连向 `LoadURL`（仅保留 `Event Construct → LoadURL`）。

---

### 问题 #8：蓝图接线首帧 `LoadURL` 竞态与关卡既有 HUD 界面重叠

- **现象**：
  1. 在 `WBP_HUDTest` 中 `Event Construct` 立即调用 `LoadURL` 时，开发者担心 CEF 宿主尚未启动完成，手动加了 `Delay 2.0`。
  2. 在 `L_Zoo_01` 中运行 PIE 测试 `WBP_HUDTest` 时，前端中控大屏与关卡内 `BP_Test_C_1`（`ATrafficPuzzleGameplayActor`）自动生成的交通解谜 HUD 叠在一起。
- **解决方案与最佳实践**：
  1. **首帧零延迟调用 `LoadURL`**：Host 侧 [HostCefClient.cpp](../Source/AcceleratedWebViewHost/HostCefClient.cpp) 已内置 `PendingUrl` / `PendingHtml` 缓存，若在浏览器实例完成 `OnAfterCreated` 之前收到 `LoadURL`，会在创建完成回调中立即自动导航。因此蓝图中**直接 `Event Construct → LoadURL` 即可，无需 `Delay`**，且切勿连接 `Event Pre Construct`。
  2. **HUD 层级隔离**：`L_Zoo_01` 默认由场景中的 `BP_Test_C_1` 生成项目玩法 HUD；纯测网页前端叠层时，可新建空白测试关卡、或在 `Add to Viewport` 时设置更高 `ZOrder` 并临时隐藏旧 HUD。

---

### 问题 #9：在前端控件上拖拽鼠标也会拖动底层 UE 3D 场景

- **现象**：
  - 在 `L_Zoo_01` PIE 中加载本地数字孪生前端后，鼠标停留在左右数据面板/按钮卡片上按下并拖拽，不仅触发网页事件，还会把底层 UE 3D 场景相机一起拖走。
- **根本原因**：
  1. **祖先 `data-ue-passthrough="true"` 误覆盖内部交互卡片（核心根因）**：
     - [HostCefClient.cpp](../Source/AcceleratedWebViewHost/HostCefClient.cpp) 中的 `evaluateCssHitAt()` 原先无条件向上遍历全部祖先节点，只要任一外层布局容器（如 `<main class="dashboard-grid" data-ue-passthrough="true">` 或 `<aside class="side-column" data-ue-passthrough="true">`）带该属性，即便内部卡片 `.interactive-card` 已显式声明 `pointer-events: auto`，仍会被误判返回 `Passthrough (1)`。
     - 又因 `AlphaAndCssHybrid` 规则赋予 `CssState == Passthrough` 更高优先级，UE 侧在鼠标移动后立即把 `SAcceleratedWebView` 切成了 `EVisibility::HitTestInvisible`，导致鼠标按下事件直接穿透落入 `SViewport` → `3DMapController`（触发 `MoveButtonDown` / `RotationButtonDown` 拖动场景）。
  2. **Fast-Flick 拖拽与滚轮拦截缺口**：
     - 快速从透明区甩入 UI 控件同帧按下时，`HandlePreProcessMouseDown` 虽吞掉 `MouseDown` 但丢弃了 `Reply.CaptureMouse()`，后续 `HandlePreProcessMouseMove` 仍放行移动事件；
     - `FAwvInputPreProcessor` 未覆写 `HandleMouseWheelOrGestureEvent`，快速滚轮可能漏给场景缩放；
     - 非左/中/右键按下时未统一 `CaptureMouse`。
- **解决方案**：
  1. **修正 CSS 命中判定继承规则**（[HostCefClient.cpp](../Source/AcceleratedWebViewHost/HostCefClient.cpp)）：`evaluateCssHitAt()` 向上回溯时，一旦遇到显式 `data-ue-passthrough="false"` 或 **子节点将 `pointer-events` 恢复为非 `"none"` 而父节点为 `"none"` 的交互岛边界（如 `.interactive-card`）**，立即终止回溯并返回 `Interactive (2)`；同时在 `mousedown` 阶段也同步刷新探针。
  2. **完善 Slate 双向拖拽锁存与滚轮拦截**（[SAcceleratedWebView.h](../Source/AcceleratedWebView/Public/SAcceleratedWebView.h) / [SAcceleratedWebView.cpp](../Source/AcceleratedWebView/Private/SAcceleratedWebView.cpp)）：
     - 在不透明 UI 上按下任意鼠标键统一 `bMouseCapturedByUi = true` + `CaptureMouse`，即使拖拽滑出卡片边界也不释放捕获；
     - Fast-Flick 路径在全部按键松开前于 `HandlePreProcessMouseMove` 直接消费并转发移动；
     - 新增 `HandleMouseWheelOrGestureEvent` 并在 `OnMouseWheel` 命中不透明 UI 时始终返回 `FReply::Handled()` 屏蔽 3D 镜头缩放；
     - 反向拖拽锁存：若是从透明 3D 场景按下发起拖拽（`!bMouseCapturedByUi && AnyMouseBtnDown`），扫过面板时保持 `HitTestInvisible`，镜头旋转不卡顿。
  3. **规范前端 HTML 透传标注**（`WebFrontend/DigitalTwinDashboard/index.html`）：仅在真正需要穿透的纯装饰/透明叶节点保留 `data-ue-passthrough="true"`，外层布局容器统一使用 CSS `pointer-events: none`。
  4. **新增自动化回归断言**（[AcceleratedWebViewAutomationTests.cpp](../Source/AcceleratedWebView/Private/Tests/AcceleratedWebViewAutomationTests.cpp)）：在 `LocalDashboardUrlAndThreeColumnPassthrough` 中新增真实 `SendMouseMove` + `AlphaAndCssHybrid` 三栏命中校验（左拦截、中穿透、右拦截）。

---

### 问题 #10：跨项目调试补齐 Slate IME（中文/CJK 输入法支持）

- **现象与需求**：
  - 将插件接入其他 UE 5.3 项目并在前端 `<input>` / `<textarea>` / 富文本中输入中文时，缺少 UE Slate `ITextInputMethodContext` 绑定，无法正常唤起系统输入法候选框或将中文组合文本上屏。
- **解决方案**：
  1. **跨进程 IME 协议扩展**（[AcceleratedWebViewIPCProtocol.h](../Source/AcceleratedWebViewCommon/Public/AcceleratedWebViewIPCProtocol.h)）：新增 UE→Host（`ImeSetComposition`、`ImeCommitText`、`ImeCancelComposition`）与 Host→UE（`ImeFocusChanged`、`ImeCompositionRangeChanged`、`ImeTextSelectionChanged`）6 条 POD 消息。
  2. **Host 侧 CEF 128 双向桥接**（[HostCefClient.cpp](../Source/AcceleratedWebViewHost/HostCefClient.cpp)、[HostMain.cpp](../Source/AcceleratedWebViewHost/HostMain.cpp)）：
     - Renderer 进程同时通过 `CefRenderProcessHandler::OnFocusedNodeChanged` 与 DOM `focusin`/`focusout`（兼容 Shadow DOM 与 `contenteditable`）上报当前可编辑元素的精确 CSS 边界；
     - Browser 进程通过 `OnImeCompositionRangeChanged` / `OnTextSelectionChanged` 回传实时字符矩形与选区，并响应 `ImeSetComposition`（带实线下划线）/ `ImeCommitText` / `ImeCancelComposition`。
  3. **模块化 Slate IME 处理器**（[AcceleratedWebViewImeHandler.h](../Source/AcceleratedWebView/Private/AcceleratedWebViewImeHandler.h) / [AcceleratedWebViewImeHandler.cpp](../Source/AcceleratedWebView/Private/AcceleratedWebViewImeHandler.cpp)）：
     - 参考 UE 5.8 `FCEFTextInputMethodContext` 连续组合序列修复实现完整 `ITextInputMethodContext`；
     - `GetTextBounds()` 采用三级回退定位（`CefCompositionBounds` → 焦点输入框 `FocusedElementBounds` → `ScreenBounds`）并严格按 `CachedGeometry` DPI 缩放，彻底消除首字候选框跳左上角；
     - `SAcceleratedWebView` 过滤 `VK_PROCESSKEY (0xE5)` 并在 `IsComposing()` 期间抑制重复 `OnKeyChar`，防止中文双字。
  4. **双 RHI 端到端实测通过**：新增 `AcceleratedWebView.IME.SlateImeCompositionAndChineseCommit` 自动化测试，在 **DX12 (`-d3ddebug`)** 与 **Vulkan (`-vulkan`)** 下均实测精准上报输入框坐标并成功上屏 `"你好世界"`（`EXIT CODE: 0`）。

---

### 问题 #11：鼠标依次划过前端选项时不同 Tooltip 切换存在延迟不跟手

- **现象**：
  - 鼠标连续扫过前端菜单项/图标按钮时，切换显示的 Tooltip 显得“慢半拍”或呈追尾滞后感。
- **根因排查（5 处叠加延迟源）**：
  1. **JS 命中探针触发 Blink 同步重排（最大单点延迟）**：原先每次 `mousemove` 在 `capture` 阶段抢跑 `document.elementFromPoint()` 并沿所有祖先节点每层调用两次 `window.getComputedStyle()`，在复杂 Vue/React 页面（15–25 层 DOM 嵌套）中强迫浏览器同步 Forced Layout，阻塞前端 Tooltip 事件响应。
  2. **UE 侧 `MouseMove` 纯尾部等待下一帧 `Tick`**：收到鼠标事件后不立即发送，强制憋到下一帧 `Tick` 才入队，凭空多出 1 帧（~16 ms）输入延迟。
  3. **Host 侧 `RunPipeReader` 历史 `MouseMove` 排队积压**：每个移动包都无脑 `CefPostTask(TID_UI)`，忙碌时 UI 线程把旧坐标逐个重放，造成 Tooltip 一格一格追着鼠标跑。
  4. **显示端刷新时机与 Global Invalidation 滞后**：`SyncLatestFrameToTexture()` 仅在 `Tick` 调用，未在 `OnPaint` 再次无锁检查，也未在新帧到达时触发 `Invalidate(EInvalidateWidgetReason::Paint)`；且 `OnAcceleratedPaint` 每帧重复投递 16ms 定时任务。
  5. **原生 HTML `title` Tooltip 缺失**：未覆写 `CefDisplayHandler::OnTooltip` 回传给 Slate。
- **解决方案**：
  1. **零 Forced Layout 探针**（[HostCefClient.cpp](../Source/AcceleratedWebViewHost/HostCefClient.cpp)）：`mousemove` 直接读 `ev.target`（免 `elementFromPoint`），同元素 `O(1)` 缓存短路，优先纯属性检查 `data-ue-passthrough`，消除大型 DOM 上的冗余 `getComputedStyle`。
  2. **Leading-Edge 4ms 鼠标直发**（[SAcceleratedWebView.cpp](../Source/AcceleratedWebView/Private/SAcceleratedWebView.cpp)）：距上次发包 ≥ 4ms 时当微秒立即直发 Pipe（0ms 排队），4ms 内高频微动合并在 `Tick` 补发，并对 `HandlePreProcessMouseMove`/`OnMouseMove` 自动去重。
  3. **Host 侧原子最新值合并**（[HostMain.cpp](../Source/AcceleratedWebViewHost/HostMain.cpp)）：Per-View `FPendingMouseMoveState` 覆写最新坐标 + 单任务去重，CEF UI 线程永远消费最新瞬间光标位置（点击/滚轮前自动冲刷）。
  4. **Tick + OnPaint 双节点零滞后上屏 + 定时器去重**：`Tick` 收到新帧调用 `Invalidate(EInvalidateWidgetReason::Paint)`，`OnPaint` 绘制前再做 1ns 无锁 `SyncLatestFrameToTexture()`；`bAlphaFlushScheduled` 原子去重静态帧冲刷定时器。
  5. **补齐原生 `title` Tooltip**：覆写 `CefDisplayHandler::OnTooltip` → `EPipeMessageType::TooltipChanged` → `SAcceleratedWebView::SetToolTipText()`。

---

### 问题 #12：多显示器（副屏）或编辑器窗口化下，无法点击选中前端输入框与按钮

- **现象**：
  - 编辑器在主显示器全屏/最大化时，点击前端按钮、输入框及自由修改 PIE 视口分辨率一切正常；
  - 一旦将编辑器移至副显示器（右侧或左侧负坐标副屏）或在主屏切换为窗口化模式，鼠标点击完全无法选中前端输入框和按钮（事件穿透到 3D 场景或热区整体错位），中文 IME 候选框也会偏回主屏。
- **根本原因（UE 5.3 `SlateCore` 源码实证）**：
  1. **`OnPaint` 的 `AllottedGeometry` 是窗口局部空间（Window-Local），不是虚拟桌面空间（Desktop-Screen）**：
     - `SWindow.cpp:2060` 传递 `GetWindowGeometryInWindow()`（原点恒为 `(0, 0)`）给 `OnPaint`，而 `SWidget.cpp:1431-1432, 1498` 明确要求通过 `AppendTransform(FSlateLayoutTransform(Args.GetWindowToDesktopTransform()))` 才能得到真实桌面坐标 `PersistentState.DesktopGeometry`。
     - 原 `SAcceleratedWebView::OnPaint` 直接执行 `CachedPaintGeometry = AllottedGeometry` 与 `ImeHandler->UpdateCachedGeometry(AllottedGeometry)`。主屏全屏时 `WindowOffset == (0, 0)` 碰巧重合；移至副屏或窗口化后 `WindowOffset != (0, 0)`，与 `MouseEvent.GetScreenSpacePosition()`（虚拟桌面空间）产生巨额错位，导致 `IsUnderLocation(ScreenSpacePos)` 返回 `false` 并强行将控件切为 `EVisibility::HitTestInvisible`。
  2. **Global Invalidation / 拖动窗口不触发 `OnPaint`**：仅在 `OnPaint` 刷新 `LastPaintFrameCounter` 与几何体，在静态页面或窗口拖动走 FastPath（`AdjustWidgetsDesktopGeometry`）时会导致帧号超时或桌面坐标陈旧。
  3. **`HandlePreProcessMouseDown` 复用拖拽锁开关**：`UpdateDynamicPassthroughVisibility` 的 3D 场景拖拽锁应仅在 `HandlePreProcessMouseMove` 生效。
- **解决方案**：
  1. 在 [SAcceleratedWebView.h](../Source/AcceleratedWebView/Public/SAcceleratedWebView.h) 与 [SAcceleratedWebView.cpp](../Source/AcceleratedWebView/Private/SAcceleratedWebView.cpp) 中将 `CachedPaintGeometry` 升级为严格桌面空间的 `CachedDesktopGeometry`，新增纯静态可单测转换函数 `ConvertPaintGeometryToDesktop(AllottedGeometry, Args.GetWindowToDesktopTransform())`（保留原始 `AllottedGeometry` 专用于 `FSlateDrawElement` 绘制）；
  2. 在 `Tick`（UE 传入的 `AllottedGeometry` 本身即是 `PersistentState.DesktopGeometry`）与 `OnPaint` 双节点同步更新 `CachedDesktopGeometry`、`LastActiveFrameCounter = GFrameCounter`、`ImeHandler->UpdateCachedGeometry(...)` 以及失效时的 `CachedOwnerWindow` 兜底；
  3. 新增专项跨环境排查指南文档 [多显示器副屏与窗口化无法点击排查与修复指南.md](./多显示器副屏与窗口化无法点击排查与修复指南.md) 与自动化回归用例 `AcceleratedWebView.Core.MultiMonitorAndWindowedDesktopGeometry`（覆盖主屏全屏、主屏窗口化、右侧异构 DPI 副屏、左侧负坐标副屏的命中与 IME 候选框对齐验证）。

---

### 问题 #13：内嵌前端原生播放本地 H.264 (`.mp4`) 背景视频与 `awvlocal://` 跨域 HTTP 206 流式读取

- **现象与需求**：
  - 标准开源版 CEF 128（关闭 `proprietary_codecs`）无法直接播放 `<video src="*.mp4">` 中的 H.264/AAC 视频；同时当页面运行在 `http://127.0.0.1:8088/` 等来源时，直接引用 `file:///D:/bg.mp4` 会被 Chromium 安全策略拦截（`Not allowed to load local resource`），且普通静态服务不支持 HTTP `206 Partial Content` Range 请求会导致无法无缝循环/拖动。
- **核心工程落地与踩坑实证**：
  1. **利用独立 Host 进程隔离优势无缝升级 H.264 CEF 150**：UE 5.3 插件 DLL 零链接 CEF 头文件/库，升级 `Source/AcceleratedWebViewHost/BuildHost.ps1` 支持 `/std:c++20` 并无需 CMake 直接用 MSVC `/MP` 自动并行构建 `libcef_dll_wrapper.lib`（182 个编译单元，首次 ~40s 后缓存复用），在 `HostCefClient.h/.cpp` 与 `HostMain.cpp` 中通过 `#if CEF_VERSION_MAJOR >= 131` 兼容 `OnBeforePopup` 新增的 `popup_id`、`WindowInfo.runtime_style = CEF_RUNTIME_STYLE_ALLOY` 与扁平 `locales/` 目录布局；部署启用 `proprietary_codecs=true` + `ffmpeg_branding="Chrome"` 的 CEF 150.0.26（官方 SHA-256 校验通过）并保留 `BuildCefWithH264.ps1` 自主源码构建脚本与 `SetupCefRuntime.ps1 -CodecProfile H264|OpenSource` 切换能力。
  2. **自定义流式本地媒体协议 `awvlocal://`**（[HostLocalScheme.h](../Source/AcceleratedWebViewHost/HostLocalScheme.h) / [HostLocalScheme.cpp](../Source/AcceleratedWebViewHost/HostLocalScheme.cpp)）：
     - 完整支持 `awvlocal://local/D:/Videos/bg.mp4` 与沙盒相对路径 `awvlocal://project/Content/Movies/bg.mp4`（防 `..` 越界），使用 Win32 `CreateFileW` + `SetFilePointerEx` + `ReadFile` 逐块响应 HTTP `206 Partial Content` / `416` / `200` / `204`，零整文件读内存；
     - **关键踩坑实证**：注册 `awvlocal` 协议时**严禁设置 `CEF_SCHEME_OPTION_LOCAL`**（`cef_types.h:3307` 明确规定 `CEF_SCHEME_OPTION_LOCAL` 会按 `file://` 同源策略拦截所有来自 `http://` / `https://` / `data:` 页面的访问，表现为 `fetch()` 报 `Failed to fetch`、`<video>` 报 `MEDIA_ERR_SRC_NOT_SUPPORTED (4)`）！移除该位、保留 `STANDARD | SECURE | CORS_ENABLED | FETCH_ENABLED` 后即刻跨域 206 畅通无阻。
  3. **UE 蓝图便利节点与本地服务升级**：新增 `UAcceleratedWebView::MakeLocalMediaURL` 蓝图纯节点与 `UAcceleratedWebViewSettings::bEnableLocalMediaScheme` 开关，并升级 `WebFrontend/DigitalTwinDashboard/server.py` 支持 HTTP 206 Range。
  4. **双 RHI 端到端真 H.264 实测全绿**：新增 `AcceleratedWebView.Media.LocalH264VideoAndRangeStream`（原生调用 Windows Media Foundation 实时生成真实 320×180 H.264 `.mp4`），在 **DX12 (`-d3ddebug`)** 与 **Vulkan (`-vulkan`)** 下均实测验证 `CanPlayH264='probably'`、`Range='206|bytes 0-255/...'`、`Playing='320x180|4|...'` 且视频画面渲染到 GPU 共享纹理中央不透明、四角保持透明穿透（6/6 PASS）。

---

### 问题 #14：打包后运行的 UE 按下 F12 打开控制台导致内嵌前端退出

- **现象与需求**：
  - 在打包后运行的 UE 环境中，按下 `F12` 触发 DevTools 后内嵌前端直接退出/消失；同时业务要求**在打包环境中仍必须保留完整的前端控制台供前端同事调试**。
- **根本原因**：
  1. **CEF 128+ OSR 进程内 `ShowDevTools(SetAsPopup(nullptr, ...), nullptr)` 崩溃与关窗强杀**：CEF 128+ 移除旧 Alloy Runtime 后，在无窗口 OSR（Alloy Style）宿主进程中弹 Chrome Style 原生 DevTools 窗易因空父句柄/打包无窗启动标志触发崩溃，且关闭唯一原生窗口会触发 Chromium `Last Browser Window Shutdown` 强杀全部 OSR Renderer；
  2. **打包产物资源遗漏与前端生产包 `window.close()` 误关**：漏打 `resources.pak` / `locales/*.pak` 会在按 F12 时触发 `ResourceBundle` `CHECK` 崩溃；生产包反调试脚本监听 F12 调 `window.close()` 会被默认 `DoClose() -> false` 放行直接关掉主页面；
  3. **Chromium 111+ / 136+ 远程调试前置条件**：未加 `--remote-allow-origins=*` 会导致外部浏览器连 DevTools WebSocket 报 `403`，未自动顺延空闲端口会导致多开端口冲突。
- **解决方案**（详见专项文档 [打包版F12控制台不退出改造与排查指南.md](./打包版F12控制台不退出改造与排查指南.md)）：
  1. **零崩溃外部浏览器直达完整控制台**：UE 侧启动 Host 前自动探测空闲端口（默认从 `9222` 向后顺延 32 个端口），Host 侧开启 `remote_debugging_port` + `--remote-allow-origins=*`；按 `F12` 或调 `OpenDevTools()` 时后台查询 `http://127.0.0.1:<Port>/json/list` 解析直达 `devtoolsFrontendUrl` 并用系统默认浏览器打开完整 Chrome DevTools（同时新增蓝图纯节点 `GetDevToolsURL()`）；
  2. **`DoClose` 防前端误关 + 隔离进程内兜底**：[HostCefClient.cpp](../Source/AcceleratedWebViewHost/HostCefClient.cpp) 仅在 UE 主动 `CloseBrowser()` 时放行 `DoClose()`，拦截网页 JS `window.close()`；仅当用户显式将 `RemoteDebuggingPort = 0` 时才走带独立 `CefClient` 的进程内 `ShowDevTools`；
  3. **控制台报错日志镜像留痕**：新增 CVar `awv.MirrorConsoleToUeLog`（默认 `1`），将前端 `console.warn/error` 同步写入 `LogAcceleratedWebView`；并补充端到端自动化用例 `AcceleratedWebView.DevTools.RemoteConsoleAndCloseGuard`。

---

## 6. 后续开发防复发红线清单（Checklist）

1. **导入外部原生 GPU 资源**：D3D12/D3D11 必须传 `ETextureCreateFlags::Shared`；跨线程/跨 API 资源销毁前，必须在 **RenderThread**（而非 `EnqueueLambda` 内）执行 `FlushRHIThreadFlushResources` → `BlockUntilGPUIdle` → `FlushRHIThreadFlushResources`。
2. **Vulkan 扩展与命令提交**：扩展注册必须在 `PostConfigInit` 阶段；任何 `VkImage` 布局变换必须走 `RHICmdList.EnqueueLambda` + `RHISetUploadImageLayout`，严禁在 RenderThread 直接操作 `ActiveCmdBuffer`。
3. **验证必带 `-d3ddebug`**：凡改动 `AcceleratedWebViewRHI` 或 `HostGpuBridge`，编译通过后必须跑一轮 `UnrealEditor-Cmd.exe -d3d12 -d3ddebug -ExecCmds="Automation RunTests AcceleratedWebView.; Quit"`，确认 D3D12 Debug Layer 零报错与 4K Resize 全绿。
4. **切 RHI 时核对实验渲染开关**：在 UE 5.3 从 Vulkan 切换至 DX12（`PCD3D_SM6`）时，需警惕仅在 DX12 下生效的实验特性（如 `r.OIT.SortedPixels`），避免引发非插件导致的 GPU Hang 误判。
5. **全局 `IInputProcessor` 必加窗口与拖拽隔离**：凡插件注册到 `FSlateApplication` 的全局输入预处理器，必须校验 `LocateWindowUnderMouse`、`GFrameCounter` 活跃性与 `!IsDragDropping()`，防止污染编辑器其它窗口（如 UMG/蓝图编辑器）；同时实现双向拖拽锁存（UI 发起拖拽全程屏蔽场景，场景发起拖拽扫过 UI 不抢焦）与滚轮预处理拦截。
6. **CSS `data-ue-passthrough` 与 `pointer-events` 语义**：外层布局容器使用 CSS `pointer-events: none`、交互卡片使用 `pointer-events: auto`；`data-ue-passthrough="true"` 仅用于半透明但需穿透的纯装饰浮层，绝不可覆盖子级交互岛。
7. **严禁把 `OnPaint` 的 `AllottedGeometry` 当作桌面坐标用于命中测试或 IME**：`OnPaint` 参数属于 Window-Local 空间（仅用于绘制图元），用于 `IsUnderLocation(ScreenSpacePos)` / `AbsoluteToLocal` / `IME GetTextBounds` 时必须通过 `Args.GetWindowToDesktopTransform()` 转换为 Desktop-Screen 空间，并在 `Tick` 中同步刷新（兼容副屏正/负坐标、窗口化、异构 DPI 与 Slate Global Invalidation）。


