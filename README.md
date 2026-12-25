<p align="center">
  <img src="ui/pixmaps/com.github.xournalpp.xournalpp.svg" width="96" height="96" alt="Xournal++ Studio Icon" />
</p>

<h1 align="center">Xournal++ Studio</h1>

<p align="center">
  受 GoodNotes 5 / Notability / Drawboard PDF 启发的现代化桌面手写与原生 PDF 批注定制版<br/>
  <em>A modern, tablet-inspired UI &amp; native in-place PDF annotation fork of Xournal++</em>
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
> **Xournal++ Studio** is an unofficial personal fork of [`xournalpp/xournalpp`](https://github.com/xournalpp/xournalpp) (based on `1.3.8`), redesigned for smoother tablet-style note-taking and seamless Windows PDF annotation workflows. Highlights include a frameless 144 DPI floating-island UI, native Windows 10/11 Aero Snap &amp; Win11 Snap Layout flyout, dual independent pen/highlighter palettes with true **Multiply** compositing, color-linked thickness previews, explicit Draw Line mode indicators, smart mouse-pan / stylus-write routing, and **in-place bidirectional PDF `/Subtype /Ink` persistence**.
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

---

## 相比上游原版的核心改进

### 1. PDF 原地双向可编辑批注（无需反复另存 `.xopp`）
- 打开 PDF 后按 `Ctrl+S` 直接覆盖保存回原 PDF，新建空白笔记默认保存格式同样为 PDF。
- 手写笔迹导出为标准 PDF `/Subtype /Ink` 矢量注释（荧光笔附带 `/BM /Multiply`），在 Edge、Drawboard PDF、Acrobat 等任意 PDF 阅读器中直接可见且可用橡皮擦编辑修改。
- 重新用 Xournal++ Studio 打开已批注 PDF 时可无损还原并继续增删改，插入空白页的手写笔迹持久保留。

### 2. 平板级无边框悬浮 UI 与沉浸专注模式
- **144 DPI 精调 64px 一体化顶栏**：左侧集中品牌菜单（可折叠传统菜单栏）、侧栏开关、带保存状态徽标的主保存键与撤销/重做；右侧集成搜索、读写模式、深浅色与专注模式切换。
- **自适应居中悬浮工具岛**：按内容宽度紧凑居中，随窗口横向收窄自动折叠，配柔和阴影与圆角留白。
- **细节与动效打磨**：大尺寸左侧页面缩略图、编辑风 PDF 目录树、无边框原生模态保存弹窗、圆形扩散深浅色主题切换动画、隐藏任务栏的沉浸专注模式。
- **悬浮搜索卡**：移至右上角搜索图标下方，完整支持中文输入法（IME）与跨页绿色结果高亮。

### 3. 钢笔 / 荧光笔双色系独立调色板与双质感线型
- **双色系独立记忆**：钢笔（圆形色块，默认墨黑 `#222F40`）与荧光笔（圆角矩形色块，模拟扁平笔头）分别记忆各自的颜色与粗细，互不干扰，切换时带 `150ms` RGB 渐变与形态缩放过渡。
- **暖→冷 6 色荧光笔预设**：
  | 颜色 | 色值 | 推荐用途 |
  | --- | --- | --- |
  | 柠檬黄（默认） | `#FFDC33` | 重点、核心概念 |
  | 蜜桃橙 | `#FF994D` | 考点、需要复习的内容 |
  | 樱花粉 | `#FF779D` | 易错点、疑问 |
  | 薰衣草紫 | `#B392FF` | 补充知识、关联内容 |
  | 晴空蓝 | `#4DBAFF` | 公式、推导 |
  | 薄荷绿 | `#48D996` | 定义、定理 |
- **40% 默认不透明度 + 全链路 Multiply 正片叠底**：可在荧光笔右侧 `▾` 卡片中于 `20%～70%` 之间自由调节（含 `25% / 40% 默认 / 55% / 70%` 快捷档与白纸黑字实时预览），底层黑色文字保持清晰锐利不发灰。
- **线型联动与橡皮自动隐藏**：粗细按钮实时跟随当前选中色绘制（钢笔为圆头墨水线段，荧光笔为 `16°` 斜切扁平荧光带）；切换到橡皮擦时自动隐藏线型选择区与前置分隔线。
- **明确的「直线绘制」标注**：开启直线模式后，画布工具岛下方中央显示可点击的 `直线绘制 · 钢笔 / 荧光笔 ×` 胶囊并切换为带当前色圆点的十字准星光标；点击胶囊、再点当前画笔按钮或按 `Esc` 立即退出返回自由书写。

### 4. 数位板 / 鼠标智能分流与效率快捷键
- 自动区分输入设备：鼠标左键拖拽与滚轮负责平移/浏览页面，数位笔落笔即书写（可在顶栏一键切换鼠标直接书写）。
- **`E` 键往返橡皮擦**（中文输入法安全）：按一下切换为 `1:1` 真实圆形范围橡皮擦，再按一下切回原画笔并伴随轻微状态微提示。

### 5. Windows 10/11 原生窗口体验与数学字体修复
- 无边框窗口完整支持拖顶最大化、左右分屏 Aero Snap、**Windows 11 悬停最大化按钮 4 组 11 格分屏布局浮窗**（含通透磨砂预览框）与最大化/还原/最小化过渡动画；全屏或贴边分屏时自动关闭圆角。
- 内置 Poppler 未嵌入 `Symbol` 字体替代修复（解决数学讲义中减号 `U+2212` 显示为方框或空白的问题）。
- 注册 Windows 10/11 默认应用能力，可直接设为系统默认 PDF 查看与批注器。

---

## 下载与使用（Windows 10/11 x64）

1. 前往 [Releases](https://github.com/beacon-of-science/xournalpp/releases) 下载最新的 `Xournal++-Studio-v1.3.8-studio.1-win64-portable.zip`。
2. 解压至任意不含受限权限的目录（例如 `D:\Xournal++-Studio\`）。
3. 双击运行 `bin\xournalpp.exe` 即可开箱使用（免安装、已随附全部 GTK3 / Poppler / QPDF / Fontconfig 运行时）。
4. 如需双击 PDF 直接打开，右键任意 `.pdf` 文件 →「打开方式」→「选择其他应用」→ 指向 `bin\xournalpp.exe` 并勾选始终使用。

> 提示：配置文件与上游 Xournal++ 共用 `%LOCALAPPDATA%\xournalpp\`，如你之前已安装官方版，首次启动会自动平滑迁移双色板默认设置。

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
