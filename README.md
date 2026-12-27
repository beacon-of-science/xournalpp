<p align="center">
  <img src="ui/pixmaps/com.github.xournalpp.xournalpp.svg" width="96" height="96" alt="Xournal++ Studio Icon" />
</p>

<h1 align="center">Xournal++ Studio</h1>

<p align="center">
  受 GoodNotes 5 / Notability / Drawboard PDF 启发的现代化桌面手写、沉浸阅读与原生 PDF 批注定制版<br/>
  <em>A modern, tablet-inspired UI, bilingual academic reading &amp; native in-place PDF annotation fork of Xournal++</em>
</p>

<p align="center">
  <a href="https://github.com/beacon-of-science/xournalpp/releases">
    <img src="https://img.shields.io/github/v/release/beacon-of-science/xournalpp?label=Release&color=295FCF" alt="Latest Release" />
  </a>
  <a href="./LICENSE">
    <img src="https://img.shields.io/badge/License-GPL--2.0%2B-3A7D5C" alt="License GPL-2.0+" />
  </a>
  <img src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-4B5563" alt="Platform Windows 10/11 x64" />
  <a href="https://github.com/xournalpp/xournalpp">
    <img src="https://img.shields.io/badge/Based%20on-Xournal%2B%2B%201.3.8-6B7280" alt="Based on Xournal++ 1.3.8" />
  </a>
</p>

---

> **English Summary & Upstream Attribution**
>
> **Xournal++ Studio** is an unofficial personal fork of [`xournalpp/xournalpp`](https://github.com/xournalpp/xournalpp) (based on `1.3.8`), redesigned for smoother tablet-style note-taking, bilingual academic paper reading, and seamless Windows PDF annotation workflows. Highlights in `v1.3.8-studio.5` include: **four first-class OCR entry points** (header `OCR` button / `Ctrl+Shift+O`, toolbar `+ Insert & Tools` menu, lasso selection `OCR` with zero-bleed exact crop, and automatic `OCR Region` hint when searching scanned PDFs or pages without a text layer) with **one-click Insert to Canvas** editable text boxes, **instant 0 ms local PDF text-layer extraction** (with an on-demand **Cloud Re-OCR** button for math/symbols and an 18 s timeout with explicit error reporting), and isolated OCR state that preserves active AI chats; a **decluttered ergonomic toolbar & header** (5 core header icons, consolidated `+ Insert & Tools` popover, compact `2×2` selection transform icon menu, and unified theme controls with **auto mist-grey paper** under dark mode); **layer blend modes (`Normal / Multiply / Screen`), lock protection, opacity sliders (5%–100%) and smooth accordion reveal animations** with full `.xopp` and in-place PDF round-trip persistence; **4 pen pressure curves** with zoom-normalized exit tapering, **4 full-feel favorite pen slots (`1–4`)**, an **`11×11` pixel-grid canvas eyedropper (`I`)**, and `Space` pan across stylus/mouse; alongside the cloud-API **multimodal AI Academic Assistant**, dual **Handwriting / Reader** workspace with SmartInk bar, **70,000+ entry offline science dictionary**, dual pen/highlighter palettes with **Multiply** compositing, **single-stroke shape recognizer**, 4 eye-care paper themes, high-refresh scroll pacing, and native Windows 10/11 Snap Layout flyout.
>
> Huge thanks to the Xournal++ Core Team and original Xournal contributors. **Please do NOT report bugs or request features for this fork in the upstream `xournalpp/xournalpp` repository** — open issues [here](https://github.com/beacon-of-science/xournalpp/issues) instead.

---

## 界面预览

### 浅色模式 · 荧光笔暖→冷色板与正片叠底（Multiply）

![Xournal++ Studio 浅色模式](readme/studio-light.png)

### 深色模式 · 钢笔圆形墨水色板与一体化暗色顶栏

![Xournal++ Studio 深色模式](readme/studio-dark.png)

### 荧光笔不透明度（20%～70%）与实时正片叠底预览

![Xournal++ Studio 荧光笔不透明度调参卡片](readme/studio-palette-popover.png)

### 多模态 AI 学术助手 · 框选识图查错与左侧栏全文导读

<table>
  <tr>
    <td align="center" width="52%">
      <img src="readme/studio-ai-vision.png" alt="多模态 AI 框选提问与手写步骤查错" /><br/>
      <sub>框选原题与手写演算双层合成识图查错（含 ↻ 重框与 LaTeX 公式块）</sub>
    </td>
    <td align="center" width="48%">
      <img src="readme/studio-ai-dock.png" alt="左侧栏停靠全文导读与页码跳转胶囊" /><br/>
      <sub>左侧栏停靠全文导读（含 Cambria Math 算子渲染与 [↗ P.x] 跳转胶囊）</sub>
    </td>
  </tr>
</table>

---

## 相比上游原版的核心改进

### 1. PDF 原地双向可编辑批注（矢量笔迹 + 标准文本标记双通道）
- 打开 PDF 后按 `Ctrl+S` 直接原地写回原 PDF，无需反复另存 `.xopp`；新建空白笔记默认保存格式同样为 PDF。
- **手写笔迹通道**：导出为标准 PDF `/Subtype /Ink` 矢量注释（荧光笔附带 `/BM /Multiply`），在 Edge、Drawboard PDF、Acrobat 等阅读器中直接可见，重新打开可无损还原并继续增删改，插入空白页的笔迹持久保留。
- **标准文本标记通道**：阅读模式下完整支持 PDF 标准高亮、下划线、波浪线、删除线与便签（Sticky Notes）无损双向读写；左侧栏新增「批注中心」，统一按类型筛选、暗色模式高对比度角标与一键跳转定位。

### 2. 手写 / 阅读 双模式分段切换与 SmartInk 极速批注
- 顶栏集成无边框分段切换按钮，在**手写创作**与**沉浸阅读**模式之间一键切换（按文档自动记忆工作模式）。
- 阅读模式下划词选区（双栏 PDF 分栏感知）即弹 `38px` 紧凑学术批注浮条，支持一键高亮、下划线、波浪线、删除线、添加便签与发起语境翻译。
- **SmartInk 快捷笔条**：阅读模式下数位笔悬停或落笔自动唤醒 `miniInkBar`，随时切换钢笔 / 荧光笔 / 橡皮擦及笔头形状与颜色，写完立刻回到流畅浏览。

### 3. 零配置 7 万词离线理工词典与多引擎学术语境翻译
- **内置 70,000+ 词条离线理工/学术双语词库**与本地 SQLite 缓存，支持常见物理量/单位识别，无需配置任何 API Key 开箱即查。
- 同时支持 **百度翻译**、**有道翻译**、**OpenAI 兼容流式 LLM 接口**及本地 **Ollama**，自动识别中英互译（EN↔ZH）并严格保持目标语种与缓存键一致。
- 提供**悬浮对照卡片**（未钉住时滚动或数位笔落笔自动收起，避免遮挡新页面）与**侧栏停靠（Dock）**两种视图，内置一键隐私开关；右上角悬浮搜索卡完整支持中文输入法（IME）、跨页绿色结果高亮与清空自动收起。

### 4. 多模态 AI 学术助手（纯云端 API · 轻薄本零负担）
- **零额外体积膨胀**：不捆绑任何本地大模型权重或新增第三方 DLL，100% 复用 Windows 原生 `WinHTTP`、`DPAPI` 密钥加密、`Cairo` 与 `GTK3`；与原有免 Key 7 万词离线/速查翻译完全独立并存，互不干扰。
- **双态统一面板（`译 速查 | ✦ AI 助手`）**：支持顶栏 `✦` 按钮 / `Ctrl+J` 唤醒，支持悬浮卡片与左侧栏停靠（Dock）两种形态并随浅色 / 深色主题动态切换富文本公式配色（含 `Cambria Math` 数学算子回退）。
- **三大核心学习工作流**：
  - **全文导读 & 本页精讲**：自动抽样目录书签、首页、末页及代表页生成结构化导读，并附可点击 `[↗ P.x]` 页码跳转胶囊；本页文字过少（纯扫描或手写页）时自动渲染含笔迹高清图交给视觉模型讲解。
  - **划词随手问 & 连续追问**：阅读模式划词浮条紧邻 `[翻译]` 提供 `[✦ 问 AI]`（快捷键 `Q` / `Ctrl+Shift+Q`），自动挂载文档背景与局部上下文，提供 `讲通俗点` / `推导逻辑` / `举个例子` 快捷芯片与流式停止（`■ 停止`）。
  - **框选公式/图表/手写查错**：支持 `Alt+拖拽` 或点击「框选提问」（单次零键盘模式，`Esc` 取消），将 PDF 底图、高亮标记与所有可见手写图层合成在同一张高清 PNG 中（支持空白手写页），提供 `解析公式` / `检查手写` / `提取 LaTeX` 快捷芯片与一键存为本页便签。
- **6 大 OpenAI 兼容预设与本机加密**：内置硅基流动（推荐默认：DeepSeek-V3 + Qwen2.5-VL-72B）、Google Gemini（`gemini-2.5-flash`）、阿里云百炼（`qwen-plus` + `qwen-vl-max`）、DeepSeek 官方（仅文本，发图时自动友好拦截提示）、本地 Ollama（免 Key 端口）与自定义 OpenAI；内联配置抽屉支持 `测试连接`（含毫秒耗时与 HTTP 401/402/403/404/429 中文说明），API Key 采用 **Windows DPAPI** 本机加密保存，绝不明文落盘。

### 5. 钢笔 / 荧光笔双色板与「平头 / 圆头」荧光笔自由选型
- **双色系独立记忆**：钢笔（圆形色块，默认墨黑 `#222F40`）与荧光笔（圆角矩形色块）分别记忆各自的颜色与粗细，互不干扰，切换时带 `150ms` RGB 渐变与形态缩放过渡。
- **暖→冷 6 色荧光笔预设**：
  | 颜色 | 色值 | 推荐用途 |
  | --- | --- | --- |
  | 柠檬黄（默认） | `#FFDC33` | 重点、核心概念 |
  | 蜜桃橙 | `#FF994D` | 考点、需要复习的内容 |
  | 樱花粉 | `#FF779D` | 易错点、疑问 |
  | 薰衣草紫 | `#B392FF` | 补充知识、关联内容 |
  | 晴空蓝 | `#4DBAFF` | 公式、推导 |
  | 薄荷绿 | `#48D996` | 定义、定理 |
- **40% 默认不透明度 + 全链路 Multiply 正片叠底**：可在荧光笔右侧 `▾` 卡片中于 `20%～70%` 之间自由调节（含 `25% / 40% 默认 / 55% / 70%` 快捷档与白纸黑字实时预览），底层黑色文字始终锐利不发灰。
- **平头 / 圆头荧光笔自由选型与光标联动**：主工具栏荧光笔调参卡与阅读模式快捷笔条（`miniInkBar`）均支持一键切换：
  - **平头模式（Flat）**：齐头矩形荧光带轨迹（实时绘制与松手终稿 `CAIRO_LINE_CAP_BUTT` 一致，端点稳定防斜切断头；细长微斜线保留真实倾角，短抖动水平/垂直线自动吸附成笔直矩形带）、工具栏**竖直矩形**粗细预览与画布 `1:1` 双描边**竖直矩形**光标。
  - **圆头模式（Round）**：经典圆润胶囊轨迹、工具栏**圆头胶囊**粗细预览与画布圆形光标。
- **线型联动与橡皮自动隐藏**：粗细按钮实时跟随当前选中色绘制；切换到橡皮擦时自动隐藏线型选择区与前置分隔线；开启直线模式后，画布工具岛下方显示可点击的 `直线绘制 · 钢笔 / 荧光笔 ×` 胶囊并切换为带当前色指示的十字准星光标（点胶囊、再点画笔或按 `Esc` 退出）。

### 6. 全新单笔几何识别引擎与护眼纸色主题
- 重写一笔成型几何识别算法，支持**直线、单翼/双翼一笔箭头、矩形、正圆、椭圆、折线与直角三角形**（轴对齐直角三角形精准保持 90°，停顿吸附不污染原有笔宽，配备图形快捷面板与动态图形图标）。
- 新增 **4 款阅读护眼纸色**：原白 / 象牙白（`#FFFEFA`）/ 暖米白（`#F8F3E8`）/ 雾灰白（`#F1F3F5`），与手写纸张样式及深浅色主题无缝联动。

### 7. 高刷流畅滚动、三态悬浮 HUD 与 Windows 10/11 原生高分屏体验
- **自适应高刷滚动与异步缓存**：滚动期间维持帧时钟泵、四边窄条阴影无损加速（亮/暗背景逐像素一致，显著降低合成耗时）、`PdfCache` 非阻塞延迟淘汰（避免扫描版 PDF 跨页锁竞争卡死主线程）与首页顶部留白精确锚定。
- **三态悬浮页码/缩放 HUD**：右下角支持完整展开、紧凑胶囊与窄窗自动折叠三种形态。
- **动态高分屏与窄窗自适应**：`100%～250%+` 动态 DPI UI 缩放；顶栏支持多级紧凑折叠，窗口可流畅收窄至 `860×660`。
- **Windows 10/11 原生窗口与兼容性**：无边框窗口完整支持拖顶最大化、Aero Snap、**Win11 悬停最大化按钮 4 组 11 格分屏布局浮窗**（磨砂预览）与缩放动画；全屏/贴边自动去圆角；自动区分鼠标浏览平移与数位笔落笔即写，`E` 键（中文输入法安全）一键往返 `1:1` 圆形橡皮擦。
- **中文路径与数学字体修复**：完整支持将便携版解压至任意中文/日文等非 ASCII 路径正常运行；内置 Poppler 未嵌入 `Symbol` 字体替代修复（解决数学讲义减号 `U+2212` 显示异常），完整随附 `libsqlite3-0.dll` 等全部传递运行时依赖。

### 8. 四大显式 OCR 入口与「一键插入画布」闭环（v1.3.8-studio.5 新增/精进）
- **随手即达的四大入口**：
  1. **顶栏常驻 `[⛶ OCR]` 按钮**（全局快捷键 `Ctrl+Shift+O`）：在任意工具或锁定图层下即可进入框选识别模式（`Esc` 取消）。
  2. **主工具岛 `[⊕ 插入与工具]` 菜单**：与插入图片、LaTeX 公式、尺规、抓手统一收纳，按需唤出。
  3. **套索选区悬浮条 `[⛶ OCR]`**：对已圈选的手写公式或图文混合区域严格按套索边界零外扩裁切（极小选区白底居中填充），杜绝框外内容混入并提升识别准确率。
  4. **扫描件搜索栏智能引导**：在无文本层的扫描版 PDF 中进行搜索（命中无文字层页面或检索无果时），自动浮现 **`[⛶ 框选 OCR]`** 胶囊提示。
- **秒级本地直提与按需云端重识**：目标区域仅为纯 PDF 文字层且无可见手写/图片叠盖时，直接 0 ms 本地提取原文并跳过云端请求；若公式/符号识别有误，可点击 **`云端重识`** 按钮按需调用视觉模型。含手写或扫描图像的区域自动走云端视觉 OCR（18 s 超时、`max_tokens=2048`），等待期间先展示可用文字层，失败时在状态栏及悬浮提示中直接显示真实错误原因；独立 OCR 状态不清空已有 AI 多轮对话；识别结果支持点击 **「插入画布」** 直接在当前页生成可编辑原生文本框（自适应深/浅纸面字色），完整纳入 `Ctrl+Z / Ctrl+Y` 撤销重做栈。

### 9. 主界面科学减负与人体工学重排（v1.3.8-studio.5 新增/精进）
- **顶栏右侧精简为 5 枚核心高频图标**：`[⛶ OCR]` `[✦ AI/速查]` `[🔍 搜索]` `[⚙ 设置]` `[⤢ 专注]`。左键点击 `✦` 可自由开合双态助手面板，右键快速切换至学术词典与翻译速查。
- **主工具岛低频收纳**：顶部第二行工具栏将图片、LaTeX 公式、框选 OCR、三角板、圆规与抓手整合进 **`[⊕ 插入与工具]`** 弹出菜单；浮动工具栏模式（`toolbarFloat1`）直铺常用工具（钢笔、荧光笔、橡皮、几何图形、套索、文本、图片、LaTeX 公式与抓手）；核心画笔/工具继续支持右下角热区与长按唤出属性卡。
- **套索悬浮条清爽重组**：将水平翻转、垂直翻转、置于顶层、置于底层收纳进**变换与排列图标按钮**弹出的 `2×2` 网格菜单；右侧 AI 芯片收敛为 `[⛶ OCR]` `[∑ 公式]` `[✦ 批改]`。
- **主题切换与深色护眼联动**：浅色 / 深色主题切换整合进顶栏 `⚙` 快捷设置（支持快捷键 `Ctrl+Shift+D`），内置 **「深色界面自动搭配柔和雾灰纸色」** 开关并持久化记忆原纸色，重启后切回浅色仍可无损恢复。

### 10. 图层混合模式、手风琴动效与专业书写笔感升级（v1.3.8-studio.5 新增/精进）
- **图层混合、锁定与不透明度**：标注图层支持 **`正常 / 叠底 / 滤色`** 三段式胶囊切换、锁定防误触与 `5%～100%` 不透明度滑动调节（帧级重绘节流），展开/收起采用 `160ms` `GtkRevealer` 丝滑手风琴过渡，全部属性在 `.xopp` 与 PDF 原位保存中完整往返持久化。
- **4 档压感响应曲线与自适应出锋**：提供轻柔出墨 / 标准线性 / 硬朗控笔 / 恒定细线 4 档压感曲线；收笔出锋按线宽与缩放归一化多段弧长采样（恒定细线自动关闭甩锋），并保护起笔图层在删层/锁定/隐藏时绝不误写至其他图层。
- **4 组完整笔感收藏槽位（`1–4`）**：左键或数字键 `1–4`（仅在手写模式画布焦点下生效）一键恢复颜色、粗细、线型、压感曲线与防抖预设；右键或工具属性弹窗保存实时同步。
- **全画布像素级取色器与快捷平移**：按 **`I`** 键开启 `11×11` 像素网格放大镜取色器（支持 `Esc` 取消、离开页面自动清空画面与 `#RRGGBB` 提示）；按住 **`Space` + 左键拖拽**在手写与阅读模式下均可随时临时抓手平移，阅读模式下轻按 `Space / Shift+Space` 仍保留翻页与标准按钮激活。

---

## 常用快捷键速查

| 快捷键 | 功能 |
| --- | --- |
| `Ctrl+Shift+O` | 启动 / 取消框选 OCR 提取文字 |
| `Ctrl+J` | 打开 / 收起 AI 学术助手与双语速查面板 |
| `Ctrl+Shift+D` | 切换浅色 / 深色主题（联动自动雾灰护眼纸色） |
| `Ctrl+R` | 切换手写创作 / 沉浸阅读模式 |
| `Ctrl+F` | 打开悬浮搜索栏（扫描 PDF 自动提示框选 OCR） |
| `Ctrl+Shift+F` | 进入 / 退出专注全屏模式 |
| `I` | 开启 / 关闭画布 `11×11` 像素放大镜取色器 |
| `1` – `4` | 手写模式下快速切换收藏笔槽（含压感与防抖预设） |
| `[` / `]` | 减小 / 增大当前画笔、荧光笔或橡皮擦粗细 |
| `Space`（按住拖拽 / 轻按） | 按住左键拖拽临时抓手平移；阅读模式轻按为翻页 |
| `E` | 一键往返橡皮擦（中文输入法安全） |
| `Q` / `T` | 阅读模式划词时快速发起 AI 提问 / 翻译 |
| `Esc` | 优先退出输入法组词、吸管、框选模式、搜索栏或弹窗 |

---

## 下载与使用（Windows 10/11 x64）

1. 前往 [Releases](https://github.com/beacon-of-science/xournalpp/releases) 下载最新的 `Xournal++-Studio-v1.3.8-studio.5-win64-portable.zip`。
2. 解压至任意目录（例如 `D:\Xournal++-Studio\`，支持含中文路径）。
3. 双击运行 `bin\xournalpp.exe` 即可开箱使用（免安装、已随附全部 GTK3 / Poppler / QPDF / SQLite / Fontconfig 运行时）。
4. 如需双击 PDF 直接打开，右键任意 `.pdf` 文件 →「打开方式」→「选择其他应用」→ 指向 `bin\xournalpp.exe` 并勾选始终使用。

> 提示：配置文件与上游 Xournal++ 共用 `%LOCALAPPDATA%\xournalpp\`，如你之前已安装官方版，首次启动会自动平滑迁移默认设置。

---

## 从源码构建（Windows MSYS2 UCRT64）

完整跨平台依赖与构建指引请参阅：
- [Windows 构建说明](readme/WindowsBuild.md)（及 [ARM64](readme/WindowsBuildArm.md)）
- [Linux 构建说明](readme/LinuxBuild.md)
- [macOS 构建说明](readme/MacBuild.md)

在 MSYS2 UCRT64 环境中安装好依赖后：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target xournalpp -j 12
```

---

## 开源协议与致谢

- 本项目为基于 [Xournal++](https://github.com/xournalpp/xournalpp) 的衍生修改版，继续严格遵循 **[GNU General Public License v2.0 or later (GPL-2.0+)](./LICENSE)** 开源发布。
- 版权归属详情请参阅 [`copyright.txt`](./copyright.txt)。
- 衷心感谢 [Xournal++ Team](https://github.com/xournalpp/xournalpp) 及原始 Xournal 项目的全部贡献者。
