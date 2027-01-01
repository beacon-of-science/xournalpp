<p align="center">
  <img src="ui/pixmaps/com.github.xournalpp.xournalpp.svg" width="88" height="88" alt="Xournal++ Studio" />
</p>

<h1 align="center">Xournal++ Studio</h1>

<p align="center">
  面向 Windows 平板与高分屏桌面的现代化手写笔记、双语学术精读与原位 PDF 批注工作台<br/>
  <em>Modern tablet-inspired note-taking, bilingual academic reading &amp; native in-place PDF annotation for Windows</em>
</p>

<p align="center">
  <a href="https://github.com/beacon-of-science/xournalpp-studio/releases">
    <img src="https://img.shields.io/github/v/release/beacon-of-science/xournalpp-studio?label=Release&color=295FCF&style=flat-square" alt="Latest Release" />
  </a>
  <a href="./LICENSE">
    <img src="https://img.shields.io/badge/License-GPL--2.0%2B-2E7D5B?style=flat-square" alt="License GPL-2.0+" />
  </a>
  <img src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-475569?style=flat-square" alt="Platform Windows 10/11 x64" />
  <a href="https://github.com/xournalpp/xournalpp">
    <img src="https://img.shields.io/badge/Upstream-Xournal%2B%2B%201.3.8-64748B?style=flat-square" alt="Based on Xournal++ 1.3.8" />
  </a>
</p>

<p align="center">
  <a href="#下载与快速上手">立即下载</a> &nbsp;·&nbsp;
  <a href="#界面掠影">界面掠影</a> &nbsp;·&nbsp;
  <a href="#核心特性">核心特性</a> &nbsp;·&nbsp;
  <a href="#工程架构与数据安全">工程架构与数据安全</a> &nbsp;·&nbsp;
  <a href="#快捷键速查">快捷键速查</a> &nbsp;·&nbsp;
  <a href="#从源码构建">从源码构建</a>
</p>

<p align="center">
  <img src="readme/studio-light.png" width="96%" alt="Xournal++ Studio 浅色工作台" /><br/>
  <sub>浅色工作台 · 悬浮工具岛、暖→冷 6 色正片叠底（Multiply）荧光笔与原位学术讲义批注</sub>
</p>

> [!IMPORTANT]
> 本项目是基于 [`xournalpp/xournalpp`](https://github.com/xournalpp/xournalpp)（`1.3.8`）的独立个人定制发行版。感谢 Xournal++ 核心团队及原 Xournal 贡献者的杰出工作。**请勿向上游仓库提交本分支的 Bug 或功能请求**，使用问题与建议请统一提交至本仓库 [Issues](https://github.com/beacon-of-science/xournalpp-studio/issues)。

<details>
<summary><b>English Overview</b> — Key capabilities at a glance</summary>

<br/>

**Xournal++ Studio** is an unofficial Windows fork of [`xournalpp/xournalpp`](https://github.com/xournalpp/xournalpp) (`1.3.8`) crafted for fluent stylus note-taking, bilingual academic reading, and seamless in-place PDF annotation.

- **In-place Editable PDF**: Save directly back to `.pdf` with standard `/Subtype /Ink` vector strokes (`/BM /Multiply` highlighters) and lossless round-trip highlights, underlines, squigglies, strike-outs, and sticky notes.
- **Tablet-grade Ink, Selection Ink Halo & Compact Layer Cards**: Independent pen/highlighter palettes, Flat/Round highlighter tips with Multiply compositing, 4 pressure curves with zoom-normalized tapering, 4 favorite pen slots (`1–4`), an `11×11` pixel-grid eyedropper (`I`), single-stroke shape recognition, a **3-layer selection ink halo & screen-down lift shadow** (A8 morphological dilation + 3-pass box blur with highlighter zero-bleed protection and crisp rim ring), and single-column compact layer cards with lock/visibility icons, opacity sliders (`5%–100%`), blend modes (`Normal / Multiply / Screen`), and a quick `+ New Layer` toolbar action.
- **Single-Column Page Sidebar & Full-Window Page Grid Overview**: Top-left sidebar toggle cycles cleanly through hidden, single-column centered page thumbnails (no horizontal scrollbar), and a full-window gallery overview with `Compact / Standard / Large` zoom tiers (`Ctrl+Scroll`), page organization actions, right-click context menus, and `Esc` exit.
- **Dual Handwriting / Reader Workspace & Spring Motion Engine**: Instant segmented toggle with per-document memory, two-column aware selection toolbar, hover-activated SmartInk bar, 4 eye-care paper tones, dark mode with automatic mist-grey paper memory, and a frame-rate-independent analytical damped-spring motion system (`60–165 Hz`, liquid sliding capsules with velocity preservation on capsule tracks, tactile stationery press-and-pop, viewfinder citation snap-focus, and `ReduceMotion` support).
- **Instant 0 ms Local OCR & Cloud Re-OCR**: Four explicit OCR entry points (`Ctrl+Shift+O`, toolbar `+ Insert & Tools`, zero-bleed lasso crop, and scanned-PDF search hint), instant local text-layer extraction with an on-demand **Cloud Re-OCR** button, an `18s` hard async deadline with explicit error reporting, and one-click insertion of editable canvas text boxes.
- **Multimodal AI Academic Assistant, Stylus Ink-Prompt Pad & 70k Offline Dictionary**: Zero-key offline science dictionary (`70,000+` entries), zero-key **Local ACP v1 CLI Agent** backend (auto-detecting local Doubao CLI with dynamic 3-tier routing & strict tool-sandbox isolation), an embedded **pressure-sensitive stylus InkPromptPad** (tight-cropped dual-zone compositing, ~10–120 extra visual tokens, auto-dehydration into text history, and `TabTip` fallback for text-only providers), alongside optional OpenAI-compatible multimodal Q&A, document digests with clickable `[↗ P.x]` jumps, and DPAPI-encrypted local API keys.
- **Crash-safe Atomic Save & Native Win10/11 HiDPI UX**: Journaled atomic save transactions (`XOPPTX1`) for `.xopp` and autosave, explicit page-order mappings for in-place PDF rewrites, leaf-locked undo safety, high-refresh scrolling, dynamic DPI scaling (`100%–250%+`), and native Windows 11 Snap Layout flyouts.

</details>

---

## 界面掠影

<p align="center">
  <img src="readme/studio-dark.png" width="96%" alt="Xournal++ Studio 深色模式" /><br/>
  <sub>深色模式 · 一体化暗色顶栏、钢笔圆形墨水色板与柔和雾灰护眼纸面</sub>
</p>

<br/>

<p align="center">
  <img src="readme/studio-palette-popover.png" width="86%" alt="荧光笔不透明度调参卡片" /><br/>
  <sub>荧光笔调参卡片 · 平头 / 圆头切换、20%–70% 不透明度快捷档与白纸黑字实时正片叠底预览</sub>
</p>

<br/>

<table>
  <tr>
    <td align="center" width="50%">
      <img src="readme/studio-ai-vision.png" height="540" alt="多模态 AI 框选提问与手写步骤查错" /><br/>
      <sub>框选原题与手写演算双层合成查错（含 ↻ 重框与 LaTeX 公式块）</sub>
    </td>
    <td align="center" width="50%">
      <img src="readme/studio-ai-dock.png" height="540" alt="侧栏停靠全文导读与页码跳转胶囊" /><br/>
      <sub>侧栏停靠全文导读（含 Cambria Math 算子渲染与 [↗ P.x] 页码跳转胶囊）</sub>
    </td>
  </tr>
</table>

---

## 核心特性

### 原位 PDF 双向批注

- 打开 PDF 直接书写，按 <kbd>Ctrl</kbd>+<kbd>S</kbd> 原位写回当前 PDF，无需反复另存 `.xopp`；新建空白笔记默认同样保存为标准 PDF。
- **矢量笔迹通道**：手写笔迹导出为标准 PDF `/Subtype /Ink` 矢量注释（荧光笔附带 `/BM /Multiply` 正片叠底），在 Edge、Acrobat、Drawboard PDF 等阅读器中直接清晰可见；重新打开可无损还原并继续增删改，插入空白页上的笔迹持久保留。
- **标准学术标记、通用 AI 便签与批注中心**：阅读模式支持高亮、下划线、波浪线、删除线与便签（Sticky Notes）的跨阅读器回读与保存；**AI 便签导出为标准 PDF 文本注释，自动简化 Markdown、数学公式及表格，并根据页面边界调整弹窗位置。保留 Studio 专用原文数据，支持在兼容阅读器间回读批注。实际显示效果取决于阅读器及其字体支持。**侧栏「批注中心」提供按类型筛选、暗色高对比度角标与一键跳转定位。

### 专业手写笔感与图层混合

- **钢笔 / 荧光笔独立双色板**：钢笔（圆形色块，默认墨黑 `#222F40`）与荧光笔（圆角矩形色块）分别记忆各自的颜色与粗细，切换时带 `150ms` 平滑色彩与形态缩放过渡；粗细按钮实时跟随当前选中色，切换橡皮擦时自动隐藏线型区；开启直线模式后，工具岛下方浮现可点击的 `直线绘制 · 钢笔 / 荧光笔 ×` 胶囊并切换为带当前色指示的十字准星光标。
- **平头 / 圆头荧光笔与 6 色暖→冷预设**：默认 `40%` 不透明度（`20%–70%` 自由调节，含 `25% / 40% 默认 / 55% / 70%` 快捷档）配合 Multiply 正片叠底，底层黑字始终锐利不发灰。**平头模式**输出齐头矩形荧光带（微斜长线保留真实倾角，短抖动横竖线自动拉直防斜切），联动 `1:1` 双描边竖直矩形光标；**圆头模式**呈现经典胶囊轨迹与圆形光标。

| 预设颜色 | 色值 | 适用场景 |
| --- | --- | --- |
| 柠檬黄（默认） | `#FFDC33` | 重点、核心概念 |
| 蜜桃橙 | `#FF994D` | 考点、待复习内容 |
| 樱花粉 | `#FF779D` | 易错点、疑问 |
| 薰衣草紫 | `#B392FF` | 补充知识、关联延伸 |
| 晴空蓝 | `#4DBAFF` | 公式、推导步骤 |
| 薄荷绿 | `#48D996` | 定义、定理 |

- **4 档压感曲线、4 组收藏笔槽与像素级取色器**：内置轻柔出墨、标准线性、硬朗控笔、恒定细线 4 档压感曲线及按线宽与缩放归一化的收笔出锋（保护起笔图层在删层、锁定或隐藏时不误写他层）；手写模式下点击或按 <kbd>1</kbd>–<kbd>4</kbd> 即可恢复颜色、粗细、线型、压感与防抖全套笔感（右键或属性弹窗实时保存）；按 <kbd>I</kbd> 开启 `11×11` 像素网格放大镜取色器（带 `#RRGGBB` 提示，离开页面自动清空画面）；集成单笔几何识别引擎，支持直线、单/双翼一笔箭头、矩形、正圆、椭圆、折线与精准 90° 直角三角形。
- **现代紧凑图层卡片**：侧栏「图层」采用全宽单列卡片布局，左侧展示小比例微缩图，右侧同轴对齐矢量锁定与显隐图标，中部实时显示透明度与混合模式摘要；选中标注层下方展开等宽左对齐的 `透度` 滑块（`5%–100%`，预留防遮挡内边距）与 `正常 / 叠底 / 滤色` 分段切换，底部工具栏集成「新建图层」，全部属性在 `.xopp` 与原位 PDF 中完整往返持久化。
- **单列页面预览与全窗口网格总览**：侧栏「页面」保持严格单列垂直居中且无横向滚动条。顶栏左上角侧栏按钮支持三态切换（关闭 → 单列预览栏 → 全窗口页面网格总览 → 回到画布，右键可快捷直切），侧栏底部也提供网格总览入口；总览页提供 `紧凑 / 标准 / 大图` 三档缩放（支持 `Ctrl+滚轮`）、页面插入/复制/前移/后移/删除与右键菜单，点击页面即跳转并退出总览，按 <kbd>Esc</kbd> 随时返回。

### 手写与阅读双模态工作台

- **双模式切换与快捷笔条**：顶栏无边框分段按钮在**手写创作**与**沉浸阅读**之间一键切换（按文档自动记忆工作模式）。阅读模式下划词具备双栏 PDF 分栏感知并弹出 `38px` 紧凑批注浮条；数位笔悬停或落笔时自动唤醒快捷笔条，随时切换钢笔、荧光笔、橡皮擦及笔头形状与颜色，落笔完毕即回到流畅浏览。
- **全栈物理弹簧动效（Studio 2.0）**：内置零依赖解析解二阶阻尼弹簧引擎（`Pop / Glide / Float / Settle` 四档，适配 `60–165 Hz` 高刷帧时钟，胶囊轨道打断反向时保留连续速度）。主工具岛与粗细槽选中胶囊、`手写 | 阅读` 与 `译 速查 | ✦ AI 助手` 分段滑块以及侧栏指示线均带液态速度拉伸与微过冲回弹；钢笔、荧光笔、橡皮、色块与粗细圆点具备按压蓄力与松手 Q 弹反馈；浮条、翻译卡、模态确认窗与保存完成对勾采用轻量落定入场（退场保持快速单调无拖泥带水）；AI 原文引用跳转改为取景框向内收拢对焦。开启系统或应用内「减少动态效果」时，关闭弹性位移与缩放动画（快速工具提示仅保留自动淡出）；笔迹坐标、滚动视口与分栏宽度严禁过冲，确保书写跟手无延迟。
- **清爽人体工学布局**：顶栏右侧精简为 **OCR、AI/速查、搜索、设置、专注** 5 枚核心高频图标（左键 `✦` 开合双态面板，右键直达词典速查）；图片、LaTeX 公式、框选 OCR、三角板、圆规与抓手整合进工具岛 **`⊕ 插入与工具`** 弹出菜单（浮动工具栏模式直铺常用工具，核心画笔继续支持右下角热区与长按唤出属性卡）；套索悬浮条将水平/垂直翻转与置顶/置底归入 `2×2` 变换图标菜单，右侧收敛为 `OCR / 公式 / 批改`。
- **4 款护眼纸色与深色自动雾灰联动**：内置原白、象牙白（`#FFFEFA`）、暖米白（`#F8F3E8`）、雾灰白（`#F1F3F5`）4 款纸色，与深浅色界面无缝联动；主题切换整合进顶栏 `⚙` 快捷设置（<kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>D</kbd>），开启「深色界面自动搭配柔和雾灰纸色」后自动持久记忆原纸色，重启后切回浅色仍无损恢复。

### 四大显式 OCR 入口与秒级直提

- **四处随手即达入口**：
  1. **顶栏常驻 `OCR` 按钮**（<kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>O</kbd>）：在任意工具或锁定图层下直接启动框选识别，按 <kbd>Esc</kbd> 取消。
  2. **主工具岛 `⊕ 插入与工具` 菜单**：与图片、LaTeX 公式、尺规、抓手统一归档，按需唤出。
  3. **套索选区悬浮条 `OCR`**：对已圈选区域严格按套索边界零外扩裁切（极小选区采用白底居中填充），杜绝框外文字混入。
  4. **扫描版 PDF 搜索栏引导**：检索命中无文本层页面或无果时，自动浮现 **`框选 OCR`** 引导胶囊。
- **0 ms 本地秒提与按需云端重识**：目标区域仅为纯 PDF 文字层且无可见手写或图片叠盖时，直接 0 ms 本地提取原文并跳过云端请求；遇内嵌数学公式编码乱码，可点击 **`云端重识`** 按需调用视觉模型。含手写或扫描图的区域自动走云端视觉 OCR（`18s` 硬超时上限），等待期间先显示底层可用文字，失败时在状态栏及悬浮提示中直接透出真实错误原因。
- **独立会话与一键插入画布**：独立 OCR 状态不清空进行中的 AI 多轮对话；重识与插入操作均强校验原页面身份，同页数重排不混拼错页，原页已删除时中止报错绝不误插他页。识别结果点击 **「插入画布」** 即可在原选区所在页生成自适应深/浅背景对比度的可编辑原生文本框，完整纳入 <kbd>Ctrl</kbd>+<kbd>Z</kbd> / <kbd>Ctrl</kbd>+<kbd>Y</kbd> 撤销重做栈。

### 多模态 AI 学术助手与 7 万词离线词典

- **免配置离线理工词库与多引擎翻译**：内置 **70,000+ 词条离线理工/学术双语词库**、常见物理量单位识别与本地 SQLite 缓存，无需任何 API Key 开箱即查；同时支持百度翻译、有道翻译、OpenAI 兼容流式接口与本地 Ollama，自动识别中英互译（EN↔ZH），配备一键隐私开关与完整支持中文输入法（IME）的跨页绿色高亮搜索卡。
- **`译 速查 | ✦ AI 助手` 双态面板**：按 <kbd>Ctrl</kbd>+<kbd>J</kbd> 唤醒，支持悬浮对照卡（未钉住时滚动或落笔自动收起）与侧栏停靠两种视图。右侧停靠栏采用固定内宽裁剪动画，开启适应页宽时，PDF 画布随侧栏同步缩放并保持阅读位置，减少开合过程中的文字重排和画面跳动；公式富文本随深浅主题动态切换配色（含 `Cambria Math` 数学算子回退）。
- **三大精读工作流**：
  - **全文导读与本页精讲**：自动抽样目录书签、首页、末页及代表页生成结构化导读并附可点击 `[↗ P.x]` 跳转胶囊；纯扫描或手写页自动渲染含笔迹高清图交由视觉模型讲解。
  - **划词随手问**：阅读模式划词浮条点击 `✦ 问 AI`（或按 <kbd>Q</kbd> / <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>Q</kbd>），自动挂载文档背景与局部上下文，提供 `讲通俗点 / 推导逻辑 / 举个例子` 快捷追问与流式停止。
  - **框选公式、手写查错与内嵌压感手写提问板**：按 <kbd>Alt</kbd>+拖拽或点击「框选提问」（单次零键盘模式，<kbd>Esc</kbd> 取消），将 PDF 底图、高亮标记与所有可见手写图层合成在同一张高清图中；使用数位笔框选时**自动展开压感手写提问板**（支持真实压感、笔尾橡皮擦除、自动扩高与 `<2ms` 紧致裁边拼图直发，单句仅增约 `10~120` 视觉 Token，AI 首行回显自动“脱水”为纯文本历史零重复传图；纯文本模型自动兜底唤起 Windows 触摸手写板）。
- **7 大 AI 接入预设（含免 Key 本地 CLI 智能体）**：内置 **本地 CLI 智能体（ACP v1 · 免 Key）**（支持零捆绑自动探测本机已登录的豆包 CLI 或任意兼容 ACP v1 的 CLI 工具，按任务动态分流快槽 / 推理槽 / 视觉槽，内置只读沙箱与工具白名单隔离防 PDF 提示词注入，提供一键扫码登录入口），以及硅基流动（推荐默认：DeepSeek-V3 + Qwen2.5-VL-72B）、Google Gemini（`gemini-2.5-flash`）、阿里云百炼（`qwen-plus` + `qwen-vl-max`）、DeepSeek 官方（仅文本，发图自动友好拦截提示）、本地 Ollama（免 Key）与自定义 OpenAI 兼容接口；内联配置抽屉支持独立 CLI/HTTP 配置隔离、连通性延迟测试与常见 HTTP 401/402/403/404/429 错误中文诊断。

---

## 工程架构与数据安全

- **零模型体积膨胀与本机密钥加密**：不捆绑任何本地大模型权重或新增第三方网络库，完全复用 Windows 原生异步 `WinHTTP`、`Cairo` 与 `GTK3`；OCR 网络栈采用合规的异步状态回调与 `HANDLE_CLOSING` 托管机制，实现严格的 `18s` 墙钟超时；API Key 采用 **Windows DPAPI** 本机用户态加密保存，绝不明文落盘。
- **高刷动效与静态定位缓存**：弹簧动效统一使用闭式解析解驱动（消除帧率差异与挂起补播），PDF 选区浮条缓存静态避让矩形避免入场动画逐帧重算包围盒，浮动工具箱拖动与吸附改走轻量级位置分配，在保持弹性手感的同时控制布局开销。
- **崩溃安全的原子保存事务**：PDF 原位保存、`.xopp` 手动保存与后台自动保存统一采用同目录临时文件暂存、硬链接/副本非破坏性备份、`XOPPTX1` 幂等回滚日志与 `MoveFileExW(..., MOVEFILE_WRITE_THROUGH)` 原子替换；结合三态路径探针与回滚失败备份保留机制，并在重排或删页撤销时精准维护底稿页码映射与伴随 `.bg.pdf` 基线，防止异常中断造成文档损坏；撤销栈使用纯叶子互斥锁与编辑版本号令牌，消除跨线程死锁并杜绝撤销/重做或拖动合并期间误标已自动保存。
- **Windows 10/11 原生高刷、高分屏与中文环境兼容**：滚动期间维持帧时钟泵，搭配四边窄条阴影加速与非阻塞异步 PDF 缓存；右下角提供完整展开、紧凑胶囊与窄窗折叠三态悬浮页码/缩放 HUD；支持 `100%–250%+` 动态 DPI 缩放与 `860×660` 窄窗多级折叠；无边框窗口完整支持拖顶最大化、Aero Snap 与 **Win11 悬停最大化按钮 4 组 11 格分屏布局浮窗**（磨砂预览）；自动区分鼠标浏览平移与数位笔落笔即写，支持精密触控板 1:1 连续双指捏合缩放与无断层平移；便携版支持解压至任意中文/非 ASCII 路径，内置 Poppler 未嵌入 `Symbol` 字体替代修复（解决数学讲义减号 `U+2212` 显示异常），随附 `libsqlite3-0.dll` 等全部运行时依赖。

---

## 下载与快速上手

1. 前往 [Releases](https://github.com/beacon-of-science/xournalpp-studio/releases) 下载最新的 `Xournal++-Studio-v2.2.4-studio-win64-portable.zip`。
2. 解压至任意目录（例如 `D:\Xournal++-Studio\`，支持含中文路径）。
3. 双击运行 `bin\xournalpp.exe` 即可开箱使用（免安装，已随附 GTK3 / Poppler / QPDF / SQLite / Fontconfig 全部运行时）。
4. 如需双击 PDF 直接打开，右键任意 `.pdf` 文件 →「打开方式」→「选择其他应用」→ 指向 `bin\xournalpp.exe` 并勾选「始终使用」。

> [!TIP]
> 配置文件与上游 Xournal++ 共用 `%LOCALAPPDATA%\xournalpp\`，如你此前已安装官方版，首次启动会自动平滑迁移默认设置。

---

## 快捷键速查

| 快捷键 | 功能 |
| --- | --- |
| <kbd>Ctrl</kbd>+<kbd>S</kbd> | 原位写回当前 PDF 或保存 `.xopp` 文档 |
| <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>O</kbd> | 启动 / 取消框选 OCR 提取文字 |
| <kbd>Ctrl</kbd>+<kbd>J</kbd> | 打开 / 收起 AI 学术助手与双语速查面板 |
| <kbd>Ctrl</kbd>+<kbd>R</kbd> | 切换手写创作 / 沉浸阅读模式 |
| <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>D</kbd> | 切换浅色 / 深色主题（联动自动雾灰护眼纸色） |
| <kbd>Ctrl</kbd>+<kbd>F</kbd> | 打开悬浮搜索栏（扫描 PDF 自动提示框选 OCR） |
| <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>F</kbd> | 进入 / 退出专注全屏模式 |
| <kbd>1</kbd>–<kbd>4</kbd> | 手写模式下快速切换收藏笔槽（含压感与防抖预设） |
| <kbd>I</kbd> | 开启 / 关闭画布 `11×11` 像素放大镜取色器 |
| <kbd>[</kbd> / <kbd>]</kbd> | 减小 / 增大当前画笔、荧光笔或橡皮擦粗细 |
| <kbd>E</kbd> | 一键往返橡皮擦（中文输入法安全） |
| <kbd>Space</kbd>（按住拖拽 / 轻按） | 按住左键拖拽临时抓手平移；阅读模式轻按翻页 |
| <kbd>Alt</kbd>+拖拽 | 框选公式、图表或手写演算区域发起视觉提问 |
| <kbd>Q</kbd> / <kbd>T</kbd> | 阅读模式划词时快速发起 AI 提问 / 翻译 |
| <kbd>Esc</kbd> | 优先退出输入法组词、取色器、框选模式、搜索栏或弹窗 |

---

## 从源码构建

完整跨平台依赖与构建说明：
- [Windows 构建说明](readme/WindowsBuild.md)（及 [ARM64](readme/WindowsBuildArm.md)）
- [Linux 构建说明](readme/LinuxBuild.md)
- [macOS 构建说明](readme/MacBuild.md)

在 MSYS2 UCRT64 环境中安装依赖后：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 12

# 生成 Windows 免安装便携目录 (build/dist) 与安装包
cd build && MSYSTEM=UCRT64 MSYSTEM_PREFIX=/ucrt64 ../windows-setup/package.sh .
```

---

## 开源协议与致谢

- 本项目为基于 [Xournal++](https://github.com/xournalpp/xournalpp) 的衍生修改版，继续严格遵循 **[GNU General Public License v2.0 or later (GPL-2.0+)](./LICENSE)** 开源发布。
- 版权归属详情请参阅 [`copyright.txt`](./copyright.txt)。
- 衷心感谢 [Xournal++ Team](https://github.com/xournalpp/xournalpp) 及原始 Xournal 项目的全部贡献者。
