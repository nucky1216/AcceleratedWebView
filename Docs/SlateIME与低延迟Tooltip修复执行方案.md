# Slate IME 与低延迟悬停/Tooltip 修复执行方案（面向跨环境终端 Agent）

> **目标仓库**：`git@github.com:nucky1216/AcceleratedWebView.git`（分支 `main`）  
> **权威参考提交**：
> - `d0bc171`：`feat(ime): implement full Slate ITextInputMethodContext & out-of-process CEF 128 CJK IME bridge (DX12+Vulkan verified)`
> - `b57f397`：`perf(input): eliminate hover/tooltip latency via zero-layout CSS probe, leading-edge MouseMove, host coalescing, OnPaint sync & OnTooltip`
>
> 本文档用于指导另一开发环境中的终端 Agent 快速同步或手动移植 **Slate IME（中/日/韩输入法）** 与 **鼠标划过选项 Tooltip 低延迟优化**，并完成全套编译与双 RHI 自动化验收。

---

## 1. 给终端 Agent 的最快执行路径（首选）

如果目标环境使用的是同一个 `AcceleratedWebView` 插件仓库且无冲突定制，**直接拉取最新 `main` 即可，无需手工改代码**：

```powershell
# 1) 在插件目录拉取最新 main（或仅 cherry-pick d0bc171 与 b57f397）
git -C "<ProjectRoot>/Plugins/AcceleratedWebView" fetch origin
git -C "<ProjectRoot>/Plugins/AcceleratedWebView" pull origin main

# 2) 更新独立宿主 AcceleratedWebViewHost.exe（包含新增的 IME + 低延迟协议！）
# 方式 A：从 GitHub Release v1.0.0 自动拉取并校验 SHA-256（需 Release 已更新至 270.59 KB 新包）
powershell -NoProfile -ExecutionPolicy Bypass -File "<ProjectRoot>/Plugins/AcceleratedWebView/Scripts/SetupCefRuntime.ps1" -SkipRuntime -Force
# 方式 B：若本机装有 MSVC + UE 5.8 CEF 128 SDK，直接从源码现场编译 Host
# powershell -NoProfile -ExecutionPolicy Bypass -File "<ProjectRoot>/Plugins/AcceleratedWebView/Source/AcceleratedWebViewHost/BuildHost.ps1"

# 3) 用 UE 5.3 UBT 编译宿主工程 Editor Target 并校验 $LASTEXITCODE == 0
& "<UE_5.3>\Engine\Build\BatchFiles\Build.bat" <ProjectName>Editor Win64 Development -Project="<ProjectRoot>\<ProjectName>.uproject" -WaitMutex
```

> **⚠ 关键提醒**：本次修复同时修改了 **UE 插件模块** 和 **独立宿主进程 `AcceleratedWebViewHost.exe`** 的 IPC 协议（新增消息号 `24..26`、`108..111`），两端必须同步更新；否则旧版 Host 不会响应 IME / Tooltip 消息。

---

## 2. 若目标环境存在本地分叉：逐文件手动移植规范

### 模块 A：补齐跨进程 Slate IME（提交 `d0bc171`）

#### A.1 跨进程 IPC 协议（`Source/AcceleratedWebViewCommon/Public/AcceleratedWebViewIPCProtocol.h`）
1. 在 `EPipeMessageType` 中新增：
   - UE → Host：`ImeSetComposition = 24`、`ImeCommitText = 25`、`ImeCancelComposition = 26`
   - Host → UE：`ImeFocusChanged = 108`、`ImeCompositionRangeChanged = 109`、`ImeTextSelectionChanged = 110`、`TooltipChanged = 111`
2. 新增 POD 结构体：`FImeRect`、`FImeSetCompositionPayloadHeader`、`FImeCommitTextPayloadHeader`、`FImeFocusChangedPayload`、`FImeCompositionRangeChangedHeader`、`FImeTextSelectionChangedPayload`。

#### A.2 Host 侧 CEF 128 IME 桥接（`Source/AcceleratedWebViewHost/HostCefClient.h/.cpp` & `HostMain.cpp`）
1. `HostCefClient.h` 引入 `#include "include/cef_dom.h"`，并在 `FAwvCefClient` 覆写：
   - `CefRenderHandler::OnImeCompositionRangeChanged` → 打包 `CharacterBounds` 发送 `ImeCompositionRangeChanged`
   - `CefRenderHandler::OnTextSelectionChanged` → 发送 `ImeTextSelectionChanged`
2. 在 `FAwvCefApp` 覆写 `CefRenderProcessHandler::OnFocusedNodeChanged(Browser, Frame, Node)`：
   - 当 `Node && Node->IsEditable()` 时，上报 `awv_ime_focus(true, Bounds)`；否则上报 `false`。
3. 在注入脚本 `kAwvBootstrapJs` 中补充 `focusin` / `focusout` 监听（递归穿透 `shadowRoot.activeElement`，覆盖 Shadow DOM / React / Vue / `contenteditable`）并调用 `__awvReportImeFocus`，附带 `getBoundingClientRect()` CSS 矩形，解决首个拼音字母候选框跳左上角的问题。
4. `HostMain.cpp` 处理 `ImeSetComposition`（构造 `CefCompositionUnderline` 实线下划线调用 `Browser->GetHost()->ImeSetComposition`）、`ImeCommitText`（`ImeCommitText(CefText, CefRange(UINT32_MAX, UINT32_MAX), 0)`）与 `ImeCancelComposition`。

#### A.3 UE 侧模块化 Slate IME 处理器（新增 `Source/AcceleratedWebView/Private/AcceleratedWebViewImeHandler.h/.cpp`）
1. 新增 `FAcceleratedWebViewTextInputMethodContext : public ITextInputMethodContext` 与 `FAcceleratedWebViewImeHandler`（对标 UE 5.8 连续选词修复）：
   - 用 `CompositionSequence` + `CompositionString` 维护组合状态；
   - `GetTextBounds()` 实现**三级回退 + DPI 缩放映射**：
     1. 优先用 CEF 实时回传的 `CefCompositionBounds`（`LocalToAbsolute(Min)` / `LocalToAbsolute(Max) - Pos`）；
     2. 首字尚未收到 `CefCompositionBounds` 时回退至 `FocusedElementBounds`（聚焦输入框精确位置）；
     3. 最后才回退 `GetScreenBounds()`。
2. 在 `AcceleratedWebViewHostClient.h/.cpp` 增加 `SendImeSetComposition` / `SendImeCommitText` / `SendImeCancelComposition` 及 `OnImeFocusChanged` / `OnImeCompositionRangeChanged` / `OnImeTextSelectionChanged` 委托。
3. 在 `SAcceleratedWebView.h/.cpp` 接线：
   - `Construct` 绑定 `FSlateApplication::Get().GetTextInputMethodSystem()`，析构时必须调用 `ImeHandler->UnbindInputMethodSystem()`；
   - `OnPaint` 同步 `ImeHandler->UpdateCachedGeometry(AllottedGeometry)`；
   - `OnFocusReceived` / `OnFocusLost` 同步 `ImeHandler->SetFocus(true / false)`；
   - `OnKeyDown` 忽略 Windows `VK_PROCESSKEY (0xE5)`；
   - `OnKeyChar` 在 `ImeHandler->IsComposing()` 为 `true` 时直接返回 `FReply::Handled()` 防止中文上屏双字。

---

### 模块 B：消除鼠标划过选项 Tooltip 延迟不跟手（提交 `b57f397`）

排查实锤的 **5 个叠加延迟源** 与精确修复要求如下：

#### B.1 消除 JS 探针强制重排（`Source/AcceleratedWebViewHost/HostCefClient.cpp`）
- **原问题**：每次 `mousemove` 在 `capture` 阶段抢先调用 `document.elementFromPoint()` 并沿祖先链每层调用两次 `getComputedStyle()`，在复杂 React/Vue（15–25 层 DOM）页面强制 Blink 同步重排，阻塞前端 Tooltip 事件。
- **修复要求**：
  1. `mousemove` 监听器**直接读取 `ev.target`**（零 `elementFromPoint` 强制布局）；
  2. 缓存 `lastTargetEl` 与 `lastTargetState`，鼠标在同一元素内移动时直接 **`O(1)` 短路返回**；
  3. 新元素优先纯属性向上遍历检查 `data-ue-passthrough`，仅当祖先存在 `data-ue-passthrough="true"` 时才检查子链路是否通过 `pointer-events: auto` 恢复交互；普通卡片仅对 `el` 自身查 1 次 `getComputedStyle`；
  4. 坐标汇报步长放宽到 `>= 16px`（状态变化时仍立即上报）。

#### B.2 Host 侧 `MouseMove` 原子最新值合并 + 定时器去重（`HostMain.cpp` & `HostCefClient.cpp`）
- **原问题**：`RunPipeReader` 对每个 `MouseMove` 无脑 `CefPostTask(TID_UI)`，忙碌时 UI 线程逐个重放积压的旧坐标，导致 Tooltip 追尾慢动作；且 `OnAcceleratedPaint` 每帧无去重排 16ms 定时任务。
- **修复要求**：
  1. 在 `FHostSessionController` 增加受轻量 `PendingMoveMutex` 保护的 `PendingMouseMoves[ViewId]`（`X, Y, Modifiers, bHasPending, bTaskPosted`）；
  2. Reader 收到 `MouseMove` 直接覆写最新坐标，仅当 `bTaskPosted` 从 `false → true` 时投递 **1 个** `FlushPendingMouseMoveOnUiThread`；
  3. 收到 `MouseButton` / `MouseWheel` 时，在分发前先调 `FlushPendingMouseMoveOnUiThread(ViewId)` 保证坐标精准；
  4. `FAwvCefClient` 增加 `std::atomic<bool> bAlphaFlushScheduled{ false }`，保证同一时刻最多只挂 1 个 16ms 静态帧冲刷定时器。

#### B.3 UE 侧 Leading-Edge 4ms 鼠标直发（`SAcceleratedWebView.h/.cpp`）
- **原问题**：所有 `MouseMove` 都存进 `PendingMouseCssPos` 死等下一帧 `Tick` 才发出，白白增加 1 帧（~16ms）输入延迟。
- **修复要求**：
  1. 新增 `SubmitOrCoalesceMouseMove(CssPos, CefMods)` 与 `FlushPendingMouseMoveIfNeeded()`；
  2. 与上次发包间隔 **`>= 0.004s` (4ms)** 且坐标/修饰键有变化时**当微秒立即调用 `Session->SendMouseMove`**（0ms 排队）；
  3. 仅在 4ms 窗口内的多余高频点（如 1000Hz 鼠标）合并进 `PendingMouseCssPos` 并在 `Tick` 尾部补发；
  4. 记录 `LastSentMouseCssPos` / `LastSentMouseModifiers` 自动跳过 `HandlePreProcessMouseMove` 与 `OnMouseMove` 对同一次 OS 事件的重复发包。

#### B.4 Tick + OnPaint 双节点零滞后上屏（`AcceleratedWebViewHostClient.h/.cpp` & `SAcceleratedWebView.cpp`）
- **修复要求**：
  1. `FAcceleratedWebViewSession::SyncLatestFrameToTexture()` 返回 `bool`（`true` 表示本帧切换了新画面）；
  2. `SAcceleratedWebView::Tick()` 中若 `SyncLatestFrameToTexture()` 返回 `true`，立即调用 `Invalidate(EInvalidateWidgetReason::Paint)`（确保开启 Slate Global Invalidation 的项目不掉帧滞后）；
  3. `SAcceleratedWebView::OnPaint()` 在 `FSlateDrawElement::MakeBox` 前再调用一次 1ns 无锁 `Session->SyncLatestFrameToTexture()`，将 Tick→Paint 之间刚到达的新帧当帧直接贴上。

#### B.5 补齐原生 HTML `title` Tooltip（`HostCefClient.h/.cpp` & `SAcceleratedWebView.cpp`）
- `FAwvCefClient` 覆写 `CefDisplayHandler::OnTooltip(InBrowser, Text)`，内容变化时发 `EPipeMessageType::TooltipChanged`；
- UE 侧 `Session->OnTooltipChanged` 绑定到 `SAcceleratedWebView`，非空时 `SetToolTipText(...)`，为空时 `SetToolTip(nullptr)`。

---

## 3. 验收标准（Definition of Done）

执行以下命令验证修复全部落地且无回归：

```powershell
# 1) 验证 DX12 + D3D12 Debug Validation Layer 全套 4 项自动化测试
& "<UE_5.3>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "<ProjectPath>.uproject" -d3d12 -d3ddebug -ExecCmds="Automation RunTests AcceleratedWebView.; Quit" -Unattended -NoSplash -NoSound -NoPause -Log

# 2) 验证 Vulkan 全套 4 项自动化测试
& "<UE_5.3>\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "<ProjectPath>.uproject" -vulkan -ExecCmds="Automation RunTests AcceleratedWebView.; Quit" -Unattended -NoSplash -NoSound -NoPause -Log
```

**必过检查项**：
1. 4 项自动化测试全部 `EXIT CODE: 0`：
   - `AcceleratedWebView.Core.ProtocolAlphaMaskAndCoalescing`
   - `AcceleratedWebView.GPU.HostSharedTextureAndAlphaMask`
   - `AcceleratedWebView.GPU.LocalDashboardUrlAndThreeColumnPassthrough`（含 4K Resize 与 `AlphaAndCssHybrid` 三栏命中）
   - `AcceleratedWebView.IME.SlateImeCompositionAndChineseCommit`（断言 `EditableFocus=1`、`Bounds` 非空、`Committed='你好世界'`）
2. D3D12 Debug Layer 针对插件共享纹理 0 Error / 0 Warning。
3. 实机 PIE 手感验收：
   - 在网页输入框切搜狗/微软拼音打字，首字候选框紧贴输入框不跳左上角，上屏无双字；
   - 快速连续划过多个带 Tooltip 的菜单项/按钮，Tooltip 即时切换无追尾拖影；
   - （高刷屏 120Hz/144Hz 推荐）将 UMG 控件 `TargetFrameRate` 调至 `120` 进一步压缩 OSR 帧节拍延迟至 8.3ms。
