# AcceleratedWebView (UE 5.3 GPU Shared-Texture WebView Plugin)

面向 **Unreal Engine 5.3 (Win64)** 的高性能跨进程 GPU 共享纹理 WebView 插件。参考 **UE 5.8 CEF 128 `OnAcceleratedPaint` 共享纹理架构** 及主流 Fab WebUI 透明穿透实践，彻底解决 4K 分辨率下传统 CPU `OnPaint` 读回导致的前端卡顿问题，同时支持全屏 UMG 网页透明区域零延迟鼠标穿透交互 UE 3D 场景。

---

## 核心特性

- **零拷贝 GPU 共享纹理（4K 60+ FPS）**：独立宿主进程运行 **CEF 150 (`proprietary_codecs=true` H.264/AAC 默认支持)** 或 **CEF 128**（`OnAcceleratedPaint`），显存内整帧 `CopyResource` 至 D3D12 双缓冲共享纹理（4K `3840×2160` 实测拷贝 ~0.36 ms），UE 侧零 CPU 读回、零等待。
- **原生本地 H.264 背景视频流式播放（`awvlocal://` + HTTP 206 Range）**：
  - 默认支持部署开启 `proprietary_codecs=true` + `ffmpeg_branding="Chrome"` 的 CEF 运行时（实测 `canPlayType('video/mp4; codecs="avc1.42E01E"') === "probably"`）；
  - 内置 `awvlocal://` 自定义安全流式协议（完整支持 HTTP `206 Partial Content` Byte-Range、零整文件读内存、支持 `awvlocal://local/D:/Videos/bg.mp4` 与项目沙盒 `awvlocal://project/Content/Movies/bg.mp4`），跨越 `http://` / `https://` / `about:blank` 直接播放与无缝循环本地 4K H.264 `.mp4` 背景视频；
  - 提供蓝图纯节点 **`MakeLocalMediaURL`（本地路径转视频 URL）**，支持中文路径自动 UTF-8 编码。
- **独立进程隔离（零修改 UE 5.3 源码）**：通过 `AcceleratedWebViewHost.exe` + `/DELAYLOAD:libcef.dll` 完全隔离 UE 5.3 内置 CEF 90，自带独立 `CefRunMessageLoop()` 与父进程 Watchdog 自动回收。
- **三大 Windows RHI 原生导入**：
  - **D3D12**：`ID3D12Device::OpenSharedHandle` + `ETextureCreateFlags::Shared`（已通过 `-d3ddebug` 零报错验证）
  - **D3D11**：`ID3D11Device1::OpenSharedResource1`
  - **Vulkan**：`PostConfigInit` 注册 `VK_KHR_external_memory_win32` + RHIThread 布局转换
- **零延迟全屏透明穿透（Alpha + CSS 双模态）**：
  - Host 侧 `RWStructuredBuffer<uint>` Compute Shader 直接将 1/8 降采样结果位打包为 1-bit Alpha 掩码（4K 仅 16 KB，实测 ~73 us），经双 Staging `DO_NOT_WAIT` + 16ms 静态帧冲刷异步写入共享内存；
  - 结合前端 CSS `pointer-events: none` / `data-ue-passthrough="true"` 探针与 Slate **双向拖拽锁存**（在前端控件拖拽/滚轮完全屏蔽 3D 场景，从透明 3D 场景拖拽扫过前端面板不抢焦）。
- **开箱即用 UMG 控件与完整 Slate IME 支持**：
  - Palette 分类 `WebView` → 拖入 `Accelerated WebView (GPU Shared)` 全屏锚定，在 `Event Construct` 直接调用 `LoadURL` 即可（内置首帧 `PendingUrl` 缓存，无需 `Delay`）；
  - 完整实现 UE Slate `ITextInputMethodContext` + CEF 128 跨进程 IME 桥接，支持中文/日文/韩文输入法在 `<input>` / `<textarea>` / `contenteditable` / Shadow DOM 中正常组词上屏，候选窗按 DPI 缩放精准贴合输入框（首字不跳左上角）；
  - 支持目标帧率、鼠标穿透开关、Alpha 阈值、HitTest 模式、页面缩放、静音、右键菜单开关、键盘/滚轮开关、F12 DevTools、双向 JS 通信（`window.ue5(event, payload)` / `window.ue.send` / `window.ue.onMessage`）。

---

## 目录结构

```text
AcceleratedWebView/
├── AcceleratedWebView.uplugin                     # PostConfigInit (RHI) + Default (UMG/Slate)
├── Binaries/                                      # [100% 被 .gitignore 忽略] UE 插件 DLL + 一键脚本下载的 Host/CEF128Runtime
├── Content/TestPages/overlay_demo.html            # 4K 透明穿透与双向 JS 通信测试页
├── Docs/
│   ├── 高性能共享纹理WebView插件设计方案.md          # 架构与跨进程共享纹理设计方案
│   ├── 高性能共享纹理WebView插件问题排查与工程复盘.md # 13 类实机排错与防复发规范
│   ├── SlateIME与低延迟Tooltip修复执行方案.md        # Slate IME 与 Tooltip 低延迟执行指南
│   └── 多显示器副屏与窗口化无法点击排查与修复指南.md  # 副屏/窗口化点击失效排查与修复指南
├── Scripts/
│   ├── SetupCefRuntime.ps1                        # 一键配置 Win64 运行时（默认 H.264 CEF 150，可选 OpenSource CEF 128）
│   └── BuildCefWithH264.ps1                       # 从官方源码自主编译带 H.264/AAC 的 CEF 动态库一键脚本
└── Source/
    ├── AcceleratedWebViewCommon/                  # 跨进程 IPC / 共享内存 POD 协议
    ├── AcceleratedWebViewRHI/                     # D3D12 / D3D11 / Vulkan 共享纹理导入与 UTexture
    ├── AcceleratedWebView/                        # Subsystem、Slate、UMG 控件、Settings 与自动化测试
    └── AcceleratedWebViewHost/                    # 纯 Win32 + D3D12/D3D11 + CEF 128 宿主纯源码与 BuildHost.ps1
```

---

## 核心组件说明：`AcceleratedWebViewHost.exe` 的作用是什么？

`AcceleratedWebViewHost.exe` 是本插件专门拆出的**独立浏览器守护与 GPU 共享纹理桥接进程**（可理解为“替 UE 5.3 专门运行 Chromium 128 并把画面直接通过显存零拷贝递给 UE 的无头浏览器外壳”），承担 4 项不可替代的职责：

1. **隔离 UE 5.3 内置的 CEF 90（解决 `libcef.dll` 冲突）**：UE 5.3 编辑器启动时主进程已加载旧版 CEF 90，无法在同进程再加载支持 GPU 共享纹理的 CEF 128；拆成独立进程并用 `/DELAYLOAD:libcef.dll` 延迟加载，实现零修改 UE 5.3 引擎源码。
2. **驱动 Chromium 128 GPU 硬件加速渲染与显存零拷贝桥接**：接收 CEF 128 `OnAcceleratedPaint` 吐出的 DXGI 共享纹理，在同一张显卡（相同 Adapter LUID）上通过 D3D11 `CopyResource` 整帧拷入 D3D12 双缓冲共享纹理，再用 Win32 `DuplicateHandle` 将显存句柄零拷贝交给 UE（支持 UE 的 D3D12 / D3D11 / Vulkan 三种 RHI 直接采样）。
3. **在 GPU 侧完成 1/8 Alpha 透明掩码计算**：通过 `RWStructuredBuffer<uint>` Compute Shader 将整帧透明度直接压缩打包为 1-bit 位图（4K 仅 16 KB）写入共享内存，并运行 V8 注入脚本同步 CSS `pointer-events` 命中态，使 UE 主进程做到 `O(1)` 零延迟透明穿透。
4. **独立原生消息泵 + 崩溃/退出自动回收**：运行独立 `CefRunMessageLoop()`，网页加载与 JS 执行完全不受 UE 主线程帧率拖累；自带 `--parent-pid` Watchdog，UE 关闭或异常退出时自动清理自身及所有 Chromium 子进程，不留僵尸进程。

---

## 依赖配置指南（必读）

### 1. 运行时预编译依赖（GitHub Release 分发，仓库 100% 纯源码）

为了保持 Git 仓库**100% 纯源码、零平台二进制污染（方便未来扩展 Linux 等平台）**，`.gitignore` 整目录忽略了 `Binaries/`、`Intermediate/` 以及所有 `*.exe / *.dll / *.so / *.dylib`。

Win64 运行时所需的两项预编译二进制均通过 **GitHub Release (`v1.0.0`) + 一键脚本** 分发（零费用、不占 Git LFS 流量）：

| Release 附件 (`v1.0.0`) | 压缩包体积 | 解压目标（自动被 `.gitignore` 忽略） | SHA-256 |
| :--- | :---: | :--- | :--- |
| [`CEF128Runtime-128.4.13-win64.zip`](https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/CEF128Runtime-128.4.13-win64.zip) | `140.04 MB`（解压 `332.94 MB`） | `Binaries/Win64/CEF128Runtime/` | `EE69CF0468479EA78DC603FFD137DAF68CB6D06635738330760959314697ECCF` |
| [`AcceleratedWebViewHost-win64.zip`](https://github.com/nucky1216/AcceleratedWebView/releases/download/v1.0.0/AcceleratedWebViewHost-win64.zip) | `270.59 KB`（解压 `~910 KB`） | `Binaries/Win64/CEF128Host/AcceleratedWebViewHost.exe` | `A2F4D3451CF6343CFFEDA378F2F64B6B91C80794FA6729A40F2FF837A7376ADA` |

#### 必需核心文件清单
运行时目录根目录下至少应包含以下文件及 `Resources/locales/`（或 `locales/`）子目录：
- `libcef.dll`（`228.88 MB`）、`chrome_elf.dll`、`libEGL.dll`、`libGLESv2.dll`、`d3dcompiler_47.dll`、`dxcompiler.dll`、`dxil.dll`、`vk_swiftshader.dll`
- `icudtl.dat`、`v8_context_snapshot.bin`、`resources.pak`、`chrome_100_percent.pak`、`chrome_200_percent.pak`
- `locales/`（或 `Resources/locales/`，含 `zh-CN.pak` / `en-US.pak` 等）

#### 插件运行时自动查找优先级（从高到低）
插件启动 `AcceleratedWebViewHost.exe` 时会自动按以下顺序查找 CEF 128 动态库，命中任一项即可直接运行：

1. **项目设置自定义路径**（最高优先级覆盖）：
   - 在 UE 编辑器打开 **`Project Settings → Plugins → Accelerated WebView → Custom Cef 128 Runtime Dir`**，填入 CEF 128 动态库所在目录（如内网共享路径或本地自定义目录）。
2. **插件内置运行时目录（推荐用于分发与无 UE 5.8 的机器）**：
   - 将 CEF 128 运行时放入：`Plugins/AcceleratedWebView/Binaries/Win64/CEF128Runtime/`（该目录已在 `.gitignore` 中忽略，不会污染 Git）。
3. **本机 UE 5.8 引擎自动复用（开发机零拷贝）**：
   - 若本机已安装 UE 5.8（默认探测 `F:/UnrealEngine/UE_5.8`、`C:/Program Files/Epic Games/UE_5.8`、`D:/UnrealEngine/UE_5.8` 等路径下的 `Engine/Binaries/ThirdParty/CEF3/Win64/128.4.13+...`），无需任何拷贝即可自动复用。

#### 获取与配置方式

- **方式 A：一键脚本自动配置（默认 H.264 原生播放版，推荐，拉库后直接跑一次）**
  ```powershell
  # 1) 默认 H264 档案（推荐）：自动下载官方 SHA-256 校验的 CEF 150 (proprietary_codecs=true) Windows64 套件，
  #    部署到 Binaries/Win64/CEF128Runtime/ 并自动用 BuildHost.ps1 编译 ABI 匹配的 AcceleratedWebViewHost.exe
  powershell -NoProfile -ExecutionPolicy Bypass -File "Plugins/AcceleratedWebView/Scripts/SetupCefRuntime.ps1"

  # 2) 切换为开源无专利编解码器档案（UE 5.8 CEF 128，仅 VP8/VP9/AV1）
  powershell -NoProfile -ExecutionPolicy Bypass -File "Plugins/AcceleratedWebView/Scripts/SetupCefRuntime.ps1" -CodecProfile OpenSource -Force

  # 3) 从本地压缩包离线安装 H.264 CEF SDK
  powershell -NoProfile -ExecutionPolicy Bypass -File "Plugins/AcceleratedWebView/Scripts/SetupCefRuntime.ps1" -FromCefSdkArchive "D:\cef_binary_150.0.26+g3457369+chromium-150.0.7871.323_windows64_minimal.tar.bz2" -Force

  # 4) 如需内网/完全自主从 Chromium 官方源码编译带 H.264 的 CEF 动态库（约需 150GB 盘 / 32GB 内存 / 2-6h）
  powershell -NoProfile -ExecutionPolicy Bypass -File "Plugins/AcceleratedWebView/Scripts/BuildCefWithH264.ps1" -WorkDir "H:\cef_build" -Branch "6613" -DeployToPlugin
  ```
- **在前端网页中播放本地 H.264 背景视频示例**：
  ```html
  <!-- 方式 1：读取本地任意磁盘绝对路径（通过 UE 蓝图 MakeLocalMediaURL 转换，支持中文路径与 HTTP 206 无缝循环） -->
  <video src="awvlocal://local/D:/Videos/city_bg_4k.mp4" autoplay loop muted playsinline
         style="position:fixed;inset:0;width:100vw;height:100vh;object-fit:cover;pointer-events:none;"></video>

  <!-- 方式 2：读取 UE 项目相对路径（沙盒限定在 ProjectDir 内） -->
  <video src="awvlocal://project/Content/Movies/city_bg_4k.mp4" autoplay loop muted playsinline></video>
  ```
  > *合规提示：H.264 / AAC 属于专利编解码器（MPEG LA / Via LA 专利池），商业对外发行产品前请自行评估专利授权合规要求；如需零专利风险，可改用 `-CodecProfile OpenSource` 并将背景视频离线转码为 WebM (VP9 / AV1)。*
- **方式 B：从官方 Spotify CEF Builds 获取对应版本**
  - 如需自行获取官方原包，可从 [CEF Automated Builds](https://cef-builds.spotifycdn.com/index.html) 下载 Windows 64-bit **`128.4.13+ge76af7e+chromium-128.0.6613.138`** 的 Standard/Minimal Distribution，将其 `Release/` 与 `Resources/` 下全部文件合并放入 `Plugins/AcceleratedWebView/Binaries/Win64/CEF128Runtime/`。
- **方式 C：私有团队改用 Git LFS 随仓库拉取（可选）**
  - 若使用自建 GitLab 或已购 GitHub LFS 流量包，可手动移除 `.gitignore` 中的 `Binaries/Win64/CEF128Runtime/` 并执行：
    ```powershell
    git lfs install
    git lfs track "Binaries/Win64/CEF128Runtime/**"
    ```
  - *注：GitHub 免费账号 LFS 仅有 1 GB 存储与 1 GB/月流量，333 MB 动态库拉取 3 次即耗尽月度配额，公开/个人仓库优先推荐使用方式 A（GitHub Release + 一键脚本）。*

---

### 2. 关于 `Binaries/`、`Intermediate/` 与跨平台演进说明

本仓库为 **100% 纯源码仓库**，`.gitignore` 整目录忽略全部 `Binaries/`、`Intermediate/` 及所有可执行/动态库文件（`*.exe / *.dll / *.so / *.dylib`）：

| 路径 | 体积 | 是否纳入 Git | 获取方式 |
| :--- | :---: | :---: | :--- |
| `Binaries/Win64/UnrealEditor-AcceleratedWebView*.dll` / `.pdb` | ~122 MB | **否（整目录忽略）** | 打开项目或执行 UBT 时从 `Source/` 自动编译 |
| `Binaries/Win64/CEF128Host/AcceleratedWebViewHost.exe` | ~885 KB | **否（整目录忽略）** | 运行 `Scripts/SetupCefRuntime.ps1` 下载，或 `BuildHost.ps1` 源码编译 |
| `Binaries/Win64/CEF128Runtime/` | ~333 MB | **否（整目录忽略）** | 运行 `Scripts/SetupCefRuntime.ps1` 下载/复制 |
| `Intermediate/` | ~15 MB | **否（整目录忽略）** | 编译中间产物，自动生成 |

> **未来 Linux 扩展规划**：当前 UMG 控件、Slate 透明穿透/双向拖拽锁存与上层协议已与平台解耦；后续扩展 Linux 时，仅需将底层 IPC 替换为 Unix Domain Socket (`SCM_RIGHTS`) + `memfd_create`，共享纹理替换为 Linux CEF DMA-BUF (`fd`) → Vulkan `VK_KHR_external_memory_fd`，并通过 GitHub Releases 分发对应平台的 ELF 宿主与 CEF Linux Runtime。

---

### 3. 游戏打包（Shipping / Development Package）依赖自动内置

在 [AcceleratedWebView.Build.cs](Source/AcceleratedWebView/AcceleratedWebView.Build.cs) 中已自动配置 `RuntimeDependencies`：
- 打包非编辑器目标（`!Target.bBuildEditor`）时，UBT 会自动将 `Binaries/Win64/CEF128Host/AcceleratedWebViewHost.exe` 以及 `Binaries/Win64/CEF128Runtime/`（若未放置则自动回退读取本地 UE 5.8 CEF 128 目录）一并打包进输出目录；
- 最终打包出的成品 `.exe` **完全自包含，目标用户机器无需安装任何 UE 5.8 或浏览器运行环境**。

---

### 4. 修改宿主源码后的重编依赖（仅二次开发 Host 时需要）

仅当你修改了 `Source/AcceleratedWebViewHost/` 下的 C++ 代码时，才需要重编 `AcceleratedWebViewHost.exe`：
- **依赖环境**：Visual Studio 2022/2026（MSVC x64 + Windows 10/11 SDK）+ CEF 128 C++ 头文件与 `libcef.lib` / `libcef_dll_wrapper.lib`（默认复用 UE 5.8 `Engine/Source/ThirdParty/CEF3/cef_binary_128.4.13+...`）。
- **一键构建命令**：
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File "Plugins/AcceleratedWebView/Source/AcceleratedWebViewHost/BuildHost.ps1"
  ```

---

## 快速接入指南

### 1. 作为子模块引入 UE 5.3 项目
```powershell
git submodule add -b main git@github.com:nucky1216/AcceleratedWebView.git Plugins/AcceleratedWebView
```
并在项目 `.uproject` 的 `Plugins` 数组中添加：
```json
{
  "Name": "AcceleratedWebView",
  "Enabled": true
}
```

### 2. 编译插件（或直接双击 `.uproject` 触发自动编译）
```powershell
& "<UE_5.3>\Engine\Build\BatchFiles\Build.bat" <ProjectName>Editor Win64 Development -Project="<ProjectPath>.uproject" -WaitMutex
```

### 3. 在全局 UMG 蓝图中使用
1. 在 UMG 设计器 Palette 搜索 **`Accelerated WebView`**，拖入 `CanvasPanel` 并设置为全屏锚定（`Anchors = Fullscreen`，Offsets 归零）。
2. 在事件图表中连接 **`Event Construct` → `LoadURL`**（**切勿**连接 `Event Pre Construct`，插件已内置 `PendingUrl` 缓存，也无需加 `Delay`）。
3. 前端页面将透明背景与布局容器设为 `background: transparent; pointer-events: none;`，在可交互卡片上设置 `pointer-events: auto;` 即可自动实现：
   - 透明区域零延迟鼠标穿透操作 UE 3D 场景；
   - 前端控件区域左/右键拖拽与滚轮滚动完全屏蔽底层 3D 场景交互。

### 4. DX12 渲染配置注意事项（UE 5.3 重要提示）
- 若项目原先使用 Vulkan 切换至 DX12（`DefaultGraphicsRHI_DX12`），请检查 `Config/DefaultEngine.ini` 中的实验性选项 **`r.OIT.SortedPixels`**——在 UE 5.3 DX12 下该选项容易导致 `Translucency::OITCombine` 触发 `DXGI_ERROR_DEVICE_HUNG` GPU 崩溃（Vulkan 下该项本就未启用），建议保持 `r.OIT.SortedPixels=False`。

---

## 运行时调试 CVar 与自动化测试

| CVar | 默认值 | 说明 |
| :--- | :---: | :--- |
| `awv.UseGpuSharedTexture` | `1` | `1`: GPU 共享纹理；`0`: 强制 CPU 共享内存回退（A/B 对比性能） |
| `awv.WebRenderScale` | `0.0` | `> 0` 时全局覆盖网页渲染分辨率缩放（如 `0.5` ~ `1.0`） |
| `awv.HitTestDebugOverlay` | `0` | `1`: 画面左上角叠绘实时 FPS / 拷贝微秒 / `UI BLOCK` vs `PASSTHROUGH` 状态条 |
| `awv.LogStats` | `0` | `1`: 周期输出宿主帧率与拷贝耗时至 Output Log |

运行 DX12 + D3D12 Debug Validation Layer 全套自动化回归（含 4K Resize 与 Alpha+CSS 混合命中探针校验）：
```powershell
& "<UE_5.3>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "<ProjectPath>.uproject" -d3d12 -d3ddebug -ExecCmds="Automation RunTests AcceleratedWebView.; Quit" -Unattended -NoSplash -NoSound -NoPause -Log
```

---

## 技术文档与排错沉淀

- [技术设计方案](Docs/高性能共享纹理WebView插件设计方案.md)
- [问题排查与工程复盘](Docs/高性能共享纹理WebView插件问题排查与工程复盘.md)
- [Slate IME 与低延迟悬停/Tooltip 修复执行方案（跨环境 Agent 指南）](Docs/SlateIME与低延迟Tooltip修复执行方案.md)
- [多显示器（副屏）与窗口化无法点击排查与修复指南](Docs/多显示器副屏与窗口化无法点击排查与修复指南.md)
- [打包版 F12 控制台不退出改造与排查指南](Docs/打包版F12控制台不退出改造与排查指南.md)
