<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/logo-wordmark-dark.svg">
  <img src="assets/logo-wordmark.svg" alt="PureShot" width="360">
</picture>

**Windows 零依赖隐私净化截图工具 — 自动去除隐写水印、屏幕暗水印、频域盲水印与图片元数据**

*Screenshot Privacy Shield with Automatic Steganographic Watermark & Metadata Removal*

[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11-0078D4?style=flat-square)](https://github.com/micallefstana1459731/PureShot)
[![Language](https://img.shields.io/badge/Engine-C%2B%2B17%20(Zero%20Deps)-00599C?style=flat-square)](https://github.com/micallefstana1459731/PureShot)
[![CI](https://github.com/micallefstana1459731/PureShot/actions/workflows/build-and-test.yml/badge.svg)](https://github.com/micallefstana1459731/PureShot/actions/workflows/build-and-test.yml)
[![License](https://img.shields.io/badge/License-GPL--3.0-green?style=flat-square)](./LICENSE)

</div>

---

## 为什么选择 PureShot？

日常截图与分享中，图片往往悄悄携带两类隐私追踪风险：
1. **显式与隐藏元数据**：EXIF、XMP、IPTC、ICC 色彩配置、PNG 文本块（`tEXt` / `iTXt` / `eXIf` / `tIME` / `pHYs`）、私有块以及图片文件末尾（`IEND` / `FFD9` 之后）的隐写附加载荷。
2. **隐写水印与屏幕盲水印**：LSB 最低有效位隐写、Alpha 通道微扰动、办公软件（钉钉/飞书/企微等）注入的低对比度斜向屏幕暗水印，以及 DWT-DCT 频域盲水印。

**PureShot** 基于 `insoxin/QQScreenShot`（QQ 截图独立提取版）深度改造，构建了一套**纯原生 C++17、零外部运行库依赖**的实时隐私净化引擎（`PureShotGuard.exe` + `PureShotClean.exe`），在保留经典截图、长截图、录屏、贴图与 OCR 能力的同时，毫秒级自动净化每一张剪贴板截图与保存的截图文件。

---

## 核心特性

- **双通道全自动拦截净化**
  - **剪贴板实时监听（`ClipboardGuard`）**：通过 `AddClipboardFormatListener` 实时拦截剪贴板截图，净化后调用 `EmptyClipboard()` 彻底清除附加格式元数据，仅写回干净的 `CF_DIB` 与无元数据 `PNG` 数据流；兼容 QQ 截图、微信截图、Snipaste、Windows `Win+Shift+S` 等任意截图工具。
    - **只处理"纯截图"**：剪贴板里同时带有文字、HTML、RTF、文件列表或 Office 对象（如复制 Excel 单元格、网页内容）时不做任何改动，避免把用户复制的内容替换成一张图片；同时尊重密码管理器等来源设置的 `ExcludeClipboardContentFromMonitorProcessing` 标记。
    - **后台处理、绝不覆盖新内容**：解码与净化在后台线程完成，托盘始终可响应；写回前在持有剪贴板时核对序列号，如果处理期间你又复制了别的内容，旧截图结果会被直接丢弃。
  - **保存目录实时监听（`FolderWatcher`）**：通过重叠 `ReadDirectoryChangesW` 异步监控 `%DESKTOP%`、`%PICTURES%`、`%DOWNLOADS%` 中匹配 `ScreenShot*;QQ截图*;QQ图片*` 的新截图并原子写回（可选在 `.privacy_backup/` 自动备份原图）。
    - **每张图只净化一次**：记录已输出文件的内容哈希（只存 64 位哈希，不存路径，跨重启持久化于 `%LOCALAPPDATA%\PureShot`），编辑器、同步盘或索引器再次触碰同一文件时不会重复滤波和重复裁边。
    - **保留文件身份**：使用 `ReplaceFileW` 原子替换，保留创建时间、ACL 以及 `Zone.Identifier`（"来自网络"标记），下载目录里的文件净化后仍会被系统视为不受信任。
- **多阶段对抗性去水印管线（4 档强度可调）**
  - 支持 `metadata`（无损仅去元数据）、`light`（轻度）、`standard`（默认推荐）、`strong`（强力），可通过托盘盾牌右键菜单实时切换并持久化到 `Bin\config.ini`。
- **二进制级容器元数据与尾部载荷剥离**
  - 原生解析 PNG、JPEG、BMP、WebP 容器结构，白名单保留核心像素块，清零 DPI 并将 `IEND` / `FFD9` 之后的尾部隐藏数据全部截断。
  - 输出容器始终与文件扩展名一致（`.png` 里不会写入 JPEG 数据）；GIF 等无法无损处理的格式会被拒绝且原文件不动，WebP 只做无损元数据清理。
  - 去水印时按图片内嵌 ICC / gAMA 先做色彩管理转换到 sRGB，广色域截图不会偏色。
- **独立 CLI 与拖拽净化**
  - `PureShotClean.exe` 支持 `--inspect`（隐写与元数据体检）、`--clean`、`--batch`、`--verify`；也可直接把图片拖到 `PureShotGuard.exe` 上一键原地净化。
- **原版痛点一并修复**
  - 自动写入 `~ WIN8RTM` 兼容模式注册表解决 Win10/Win11 下原版多线程闪退（Issues #18 / #27）。
  - 单实例命名互斥锁防止重复拉起多个托盘图标（Issue #24）。
  - 提供 `scripts\DownloadBinaries.ps1` 一键下载原版运行时文件（支持 7-Zip 与 Windows 内置 `tar.exe` 自动回退），解决仓库克隆后缺少 `Bin` 可执行文件的问题（Issues #13 / #22 / #26）。

---

## 多阶段图像净化管线

```mermaid
flowchart LR
    A["输入图像 / 剪贴板 DIB"] --> B["1. Alpha 通道净化<br/>(压平近不透明隐写)"]
    B --> C["2. 双峰平场中值 + 紧致双边滤波<br/>(精准擦除屏幕暗水印, 保留壁纸/文字锐度)"]
    C --> D["3. 4:4:4 边缘保护 DWT + LL1/8x8 DCT<br/>(仅扰动中频盲水印, 不衰减文字边缘, 无 4:2:0 色度渗色)"]
    D --> E["4. 无模糊素数网格错位<br/>(1x1 / 3x2 非对称微裁, 零重采样模糊)"]
    E --> F["5. 无格点 CSPRNG LSB 随机化<br/>(模 4 均匀零均值噪声, 纯色面板零噪点, 不留工具指纹)"]
    F --> G["6. 二进制容器剥离<br/>(仅保留核心像素块, 截断 EOF, JPEG Q=98)"]
```

### 4 档净化强度与实测指标（v3 无指纹多线程管线）

以下数据来自本仓库自动化对抗验证套件 [`tests/verify_purifier.py`](./tests/verify_purifier.py) 的实际测试结果（盲水印 BER 基于 64 bit 载荷，每次运行在随机水平附近波动）：

| 强度 (`WatermarkLevel`) | 核心策略 | 屏幕暗水印消除率 (±6/255) | DWT-DCT 盲水印误码率 (BER) | LSB / Alpha 隐写 | 画质表现 (PSNR / SSIM) |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **`metadata`** | 纯无损二进制剥离元数据与 EOF 载荷 | — | — | 保留原始像素 | **PSNR = ∞**（像素完全无损） |
| **`light`** | Alpha 压平 + 3×3 双峰滤波 + 无格点 LSB 随机化 | 轻度平滑 | — | **提取率降至随机水平** | **57.2 dB / 0.9998** |
| **`standard`** *(默认)* | + 5×5 双峰/双边滤波 + 4:4:4 边缘保护 DWT/DCT + `(1,1)` 无模糊错位 | **96.7%** | **~45%**（随机水平） | **提取率降至随机水平** | **46.6 dB / 0.9925** |
| **`strong`** | + 2 级边缘保护 DWT + `LL1` 中频对扰动 + `(3,2)` 非对称错位 + 微伽马 | **纯背景 std ≈ 1.0** | **~35–60%**（随机水平） | **提取率降至随机水平** | **41.0 dB / 0.9761** |

> LSB 处理不再把像素量化到 4 的倍数（旧版输出 100% 落在该格点上，本身就是"被 PureShot 处理过"的指纹），改为对非平坦像素加模 4 均匀、零均值的 CSPRNG 噪声：最低 2 位与原数据统计无关，输出值分布接近自然图像。

**性能**：各阶段按行分带多线程并行。3840×2160 截图实测 `light` 0.9 s、`standard` 1.4 s、`strong` 1.6 s（旧版单线程分别为 1.8 / 4.4 / 4.5 s）。

---

## 容器元数据清理矩阵

| 格式 | 保留内容 | 彻底清除内容 |
| :--- | :--- | :--- |
| **PNG** | 白名单保留 `IHDR`、`PLTE`、`tRNS`、`IDAT`、`IEND`；`metadata` 模式下默认另保留纯色彩块 `sRGB`/`gAMA`/`cHRM`/`cICP`/`iCCP` | `tEXt`、`zTXt`、`iTXt`、`eXIf`、`tIME`、`pHYs`、私有块及 `IEND` 尾部载荷 |
| **JPEG** | `SOI`、`SOF*`、`DHT`、`DQT`、`DRI`、`SOS`、`EOI`（干净 16B `APP0`）、`APP14 Adobe`（CMYK/YCCK 色彩变换标志）；`metadata` 模式下默认保留 `APP2 ICC_PROFILE` | 其余 `APP1`~`APP15`（EXIF / XMP / IPTC / MPF 等）、`COM` 注释、APP0 缩略图及 `FFD9` 尾部载荷 |
| **BMP** | 标准文件头 + 信息头 + 像素数据 | 清零 `biXPelsPerMeter` / `biYPelsPerMeter` DPI 并截断尾部附加数据 |
| **WebP** | 白名单保留 `VP8 `/`VP8L`/`VP8X`/`ALPH`/`ANIM`/`ANMF`；`metadata` 模式下默认保留 `ICCP` | `EXIF`、`XMP ` 及任何未知/私有块，同步清除 `VP8X` 标志位及尾部载荷 |
| **TIFF** | 通过 GDI+ 无损 LZW 重新编码 | 原文件全部标签 |
| **剪贴板** | 24 位干净 `CF_DIB` + 无元数据 `PNG` 流 | `EmptyClipboard()` 清除所有来源应用附加元数据格式 |

---

## 快速开始

### 环境要求
- **运行环境**：Windows 10 / Windows 11（64 位，无需安装任何额外运行库）
- **源码编译**：MSYS2 UCRT64 / MinGW-w64 (`g++` C++17)

### 0. 直接下载（推荐）
在 [Releases](https://github.com/micallefstana1459731/PureShot/releases) 下载 `PureShot-windows-x64.zip`（打 `v*` 标签时由 CI 自动编译、测试并发布）。

### 1. 克隆并编译
```powershell
git clone https://github.com/micallefstana1459731/PureShot.git
cd PureShot
.\build.ps1
```
编译完成后会在 `QQScreenShot\Bin\` 下生成：
- `PureShotGuard.exe` — 后台托盘隐私守护主程序（支持拖放图片原地净化）
- `PureShotClean.exe` — 命令行检测、单张及批量净化工具

### 2. 下载原版 QQ 截图运行时组件
仓库不包含原版 `QQScreenShot.exe` 等可执行文件，首次使用完整截图功能前运行：
```powershell
.\scripts\DownloadBinaries.ps1
```
> 若需要离线 PaddleOCR 识别组件，可附加 `-IncludePaddleOCR` 参数。脚本会自动检测 7-Zip 或系统内置 `tar.exe` 完成解压，并保留你的 `config.ini`。

### 3. 初始化并启动
进入 `QQScreenShot\` 目录运行 `Init.bat`：
- 自动为 `Bin\QQScreenShot.exe` 写入 `~ WIN8RTM` 兼容模式。
- 在桌面创建 **`QQ截图(隐私保护).lnk`** 快捷方式。

双击桌面快捷方式即可启动：右下角系统托盘会出现**绿色盾牌图标**与 **QQ 截图图标**，按 `Ctrl+Alt+A` 截图即可享受自动去水印与去元数据保护。

---

## 独立使用方式（无需 QQ 截图组件）

即使不下载原版 QQ 截图二进制文件，PureShot 的净化引擎也可独立运行：

### 托盘守护（配合任意截图工具）
```powershell
.\QQScreenShot\Bin\PureShotGuard.exe --guard-only
```
也可以直接把一张或多张图片文件拖拽到 `PureShotGuard.exe` 图标上完成一键原地净化。

### 命令行工具 (`PureShotClean.exe`)
```powershell
$cli = ".\QQScreenShot\Bin\PureShotClean.exe"

# 检测图片元数据、尾部载荷及隐写特征（Alpha / LSB 熵值）
& $cli --inspect .\sample.png

# 净化单张图片并校验输出无任何元数据残留
& $cli --clean .\input.png .\output.png --level=standard --verify

# 仅无损剥离元数据（不修改任何像素；默认保留色彩配置，加 --strip-color-profile 一并删除）
& $cli --clean .\photo.jpg .\photo_clean.jpg --level=metadata

# 递归批量净化整个截图目录
& $cli --batch C:\Screenshots --level=standard --recursive
```

---

## 隐私配置说明 (`QQScreenShot/Bin/config.ini`)

`[Privacy]` 段支持以下配置项（也可直接右键托盘绿色盾牌图标实时切换）：

| 配置项 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `Enabled` | `1` | 隐私保护总开关（`1` 开启 / `0` 暂停） |
| `StripMetadata` | `1` | 自动去除元数据与尾部隐写载荷 |
| `RemoveWatermark` | `1` | 自动去除隐写水印与屏幕盲水印 |
| `WatermarkLevel` | `standard` | 清理强度：`metadata` / `light` / `standard` / `strong` |
| `WatchClipboard` | `1` | 实时监控并净化剪贴板截图 |
| `ClipboardScope` | `all` | `all`（所有剪贴板截图）或 `qqscreenshot`（仅 QQ 截图运行期间） |
| `ClipboardSkipRichContent` | `1` | 剪贴板同时含文字/HTML/文件/Office 数据时不处理图片；若你的截图工具会附带文字导致截图未被净化，可设为 `0` |
| `WatchFolders` | `1` | 实时监控常见目录中新保存的截图 |
| `WatchPaths` | `%DESKTOP%;%PICTURES%;%DOWNLOADS%` | 监控目录列表（分号分隔，支持环境变量） |
| `FilePatterns` | `ScreenShot*;QQ截图*;QQ图片*` | 自动净化的文件名通配符（不区分大小写） |
| `NotifyOnClean` | `1` | 每次自动净化后显示托盘提示 |
| `BackupOriginal` | `0` | 净化前先备份原图至同目录 `.privacy_backup\` |
| `AutoCompatMode` | `1` | 自动为 `QQScreenShot.exe` 配置 `~ WIN8RTM` 兼容模式 |
| `LaunchQQScreenShot` | `1` | 启动守护时自动拉起 `QQScreenShot.exe` |
| `ExitWithQQScreenShot` | `1` | 被拉起的 `QQScreenShot.exe` 退出时同步退出守护 |
| `AllowMicroCrop` | `1` | 允许 `standard`/`strong` 模式微裁 1~2px 以破坏固定网格水印 |
| `KeepColorProfile` | `1` | `metadata` 模式下保留纯色彩信息（sRGB/gAMA/cHRM/ICC）避免偏色；`0` 则一并删除（ICC 描述字段可能含显示器型号） |

运行日志 `privacy_guard.log` 写在 `Bin\` 目录（不可写时改为 `%LOCALAPPDATA%\PureShot\`），超过 1 MB 自动轮转为 `.log.1`，日志中只记录文件名不记录完整路径。

---

## 自动化测试

- `tests/verify_purifier.py`：对抗验证套件，覆盖元数据剥离、EOF 载荷、1/2-bit LSB 隐写（含格点指纹检查）、Alpha 隐写、±6 对比度屏幕暗水印、Haar DWT + 8×8 DCT 频域盲水印、画质门禁、扩展名与格式一致性、MOTW 保留、JPEG 色彩段，并调用 C++ 单元测试 `build\unit_tests.exe`。
- `tests/verify_guard.py`：启动真实 `PureShotGuard.exe` 做端到端测试，覆盖纯截图被净化、图文混合内容不被改动、来源排除标记、处理期间复制新内容不被覆盖、监控目录只净化一次、MOTW 保留。（会占用系统剪贴板，运行前请先退出正在运行的守护进程。）

```powershell
python .\tests\verify_purifier.py
python .\tests\verify_guard.py
```

---

## 项目结构

```text
PureShot/
├── src/                        # C++17 零依赖隐私净化核心与守护进程源码
│   ├── config.{h,cpp}          # UTF-8 INI 读写（无损保留原段注释）、路径与通配符解析
│   ├── image_buffer.h          # 统一 RGBA 像素缓冲区与 FNV-1a 内容哈希
│   ├── metadata_stripper.*     # PNG / JPEG / BMP / WebP 二进制容器剥离与检测
│   ├── gdiplus_codec.*         # GDI+ 编解码、CF_DIB/DIBV5 转换与干净编码封装
│   ├── watermark_remover.*     # 6 阶段去隐写/去盲水印管线与文件原子净化（ReplaceFileW 保留 MOTW）
│   ├── parallel.h              # 行分带多线程辅助
│   ├── clipboard_policy.*      # 剪贴板格式判定（纯函数，可单元测试）
│   ├── clipboard_guard.*       # 剪贴板监听、后台净化线程与序列号校验回写
│   ├── folder_watcher.*        # 重叠 ReadDirectoryChangesW 目录监控、输出哈希去重与可选备份
│   ├── launcher.*              # WIN8RTM 兼容层自动写入与进程检测拉起
│   ├── tray_app.*              # Win32 托盘盾牌图标、右键菜单与手动批量对话框
│   ├── main_guard.cpp          # PureShotGuard.exe 入口（支持拖放与 --guard-only）
│   └── main_cli.cpp            # PureShotClean.exe CLI 入口
├── scripts/
│   └── DownloadBinaries.ps1    # 一键下载提取原版 QQ 截图运行时文件
├── tests/
│   ├── verify_purifier.py      # 对抗性水印/元数据/画质/格式自动化验证套件
│   ├── verify_guard.py         # 守护进程端到端测试（剪贴板与目录监控）
│   └── unit_tests.cpp          # 纯逻辑 C++ 单元测试
├── QQScreenShot/
│   ├── Init.bat                # 兼容模式自动配置与桌面快捷方式创建
│   ├── 使用说明.md              # 中文详细使用说明
│   └── Bin/config.ini          # 统一配置文件（[Global] + [OCR] + [Privacy]）
├── .github/workflows/          # GitHub Actions 编译、测试，打 v* 标签自动发布 Release
├── build.ps1 / build.bat       # MinGW C++17 一键编译脚本
└── LICENSE                     # GPL-3.0 开源许可证
```

---

## 致谢与许可证

- 原版 QQ 截图独立提取版基于看雪安全开发者 **0xEEEE** 逆向作品与上游仓库 [insoxin/QQScreenShot](https://github.com/insoxin/QQScreenShot)。
- 本项目新增源码与文档依据上游 [GPL-3.0](./LICENSE) 协议开源。
