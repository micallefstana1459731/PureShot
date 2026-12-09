<div align="center">

# PureShot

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

**PureShot** 基于 `insoxin/QQScreenShot`（QQ 截图独立提取版）深度改造，构建了一套**纯原生 C++17、零外部运行库依赖**的实时隐私净化引擎（`QQScreenShotGuard.exe` + `QQScreenShotClean.exe`），在保留经典截图、长截图、录屏、贴图与 OCR 能力的同时，毫秒级自动净化每一张剪贴板截图与保存的截图文件。

---

## 核心特性

- **双通道全自动拦截净化**
  - **剪贴板实时监听（`ClipboardGuard`）**：通过 `AddClipboardFormatListener` 实时拦截剪贴板截图，净化后调用 `EmptyClipboard()` 彻底清除附加格式元数据，仅写回干净的 `CF_DIB` 与无元数据 `PNG` 数据流；兼容 QQ 截图、微信截图、Snipaste、Windows `Win+Shift+S` 等任意截图工具。
  - **保存目录实时监听（`FolderWatcher`）**：通过重叠 `ReadDirectoryChangesW` 异步监控 `%DESKTOP%`、`%PICTURES%`、`%DOWNLOADS%` 中匹配 `ScreenShot*;QQ截图*;QQ图片*` 的新截图并原子写回（可选在 `.privacy_backup/` 自动备份原图）。
- **多阶段对抗性去水印管线（4 档强度可调）**
  - 支持 `metadata`（无损仅去元数据）、`light`（轻度）、`standard`（默认推荐）、`strong`（强力），可通过托盘盾牌右键菜单实时切换并持久化到 `Bin\config.ini`。
- **二进制级容器元数据与尾部载荷剥离**
  - 原生解析 PNG、JPEG、BMP、WebP 容器结构，白名单保留核心像素块，清零 DPI 并将 `IEND` / `FFD9` 之后的尾部隐藏数据全部截断。
- **独立 CLI 与拖拽净化**
  - `QQScreenShotClean.exe` 支持 `--inspect`（隐写与元数据体检）、`--clean`、`--batch`、`--verify`；也可直接把图片拖到 `QQScreenShotGuard.exe` 上一键原地净化。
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
    E --> F["5. 渐变自适应 Bayer LSB 清零<br/>(纯色面板零噪点, 暗部渐变零色带)"]
    F --> G["6. 二进制容器剥离<br/>(仅保留核心像素块, 截断 EOF, JPEG Q=98)"]
```

### 4 档净化强度与实测指标（v2 高保真 4:4:4 管线）

以下数据来自本仓库自动化对抗验证套件 [`tests/verify_purifier.py`](./tests/verify_purifier.py) 的实际测试结果：

| 强度 (`WatermarkLevel`) | 核心策略 | 屏幕暗水印消除率 (±6/255) | DWT-DCT 盲水印误码率 (BER) | LSB / Alpha 隐写清除 | 画质表现 (PSNR / SSIM) |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **`metadata`** | 纯无损二进制剥离元数据与 EOF 载荷 | — | — | 保留原始像素 | **PSNR = ∞**（像素完全无损） |
| **`light`** | Alpha 压平 + 3×3 双峰滤波 + 渐变自适应 LSB 清零 | 轻度平滑 | — | **100% 清除** | **46.45 dB / 0.9994** |
| **`standard`** *(默认)* | + 5×5 双峰/双边滤波 + 4:4:4 边缘保护 DWT/DCT + `(1,1)` 无模糊错位 | **99.9%**（残留降至 0.00） | **42.2%**（提取率跌至随机水平） | **100% 清除** | **44.47 dB / 0.9896** |
| **`strong`** | + 2 级边缘保护 DWT + `LL1` 中频对扰动 + `(3,2)` 非对称错位 + 微伽马 | **纯背景 std = 0.64** | **39.1%**（提取率跌至随机水平） | **100% 清除** | **40.55 dB / 0.9706** |

---

## 容器元数据清理矩阵

| 格式 | 保留内容 | 彻底清除内容 |
| :--- | :--- | :--- |
| **PNG** | 仅白名单保留 `IHDR`、`PLTE`、`tRNS`、`IDAT`、`IEND` | `tEXt`、`zTXt`、`iTXt`、`eXIf`、`tIME`、`pHYs`、`iCCP`、私有块及 `IEND` 尾部载荷 |
| **JPEG** | `SOI`、`SOF*`、`DHT`、`DQT`、`DRI`、`SOS`、`EOI`（干净 16B `APP0`） | `APP1`~`APP15`（EXIF / XMP / IPTC / ICC）、`COM` 注释、APP0 缩略图及 `FFD9` 尾部载荷 |
| **BMP** | 标准文件头 + 信息头 + 像素数据 | 清零 `biXPelsPerMeter` / `biYPelsPerMeter` DPI 并截断尾部附加数据 |
| **WebP** | 图像编码块与动画/透明块 | 剔除 RIFF `EXIF`、`XMP `、`ICCP` 块并清除 `VP8X` 对应标志位及尾部载荷 |
| **剪贴板** | 24 位干净 `CF_DIB` + 无元数据 `PNG` 流 | `EmptyClipboard()` 清除所有来源应用附加元数据格式 |

---

## 快速开始

### 环境要求
- **运行环境**：Windows 10 / Windows 11（64 位，无需安装任何额外运行库）
- **源码编译**：MSYS2 UCRT64 / MinGW-w64 (`g++` C++17)

### 1. 克隆并编译
```powershell
git clone https://github.com/micallefstana1459731/PureShot.git
cd PureShot
.\build.ps1
```
编译完成后会在 `QQScreenShot\Bin\` 下生成：
- `QQScreenShotGuard.exe` — 后台托盘隐私守护主程序（支持拖放图片原地净化）
- `QQScreenShotClean.exe` — 命令行检测、单张及批量净化工具

### 2. 下载原版 QQ 截图运行时组件
由于第三方二进制文件不随源码仓库提交，首次使用完整截图功能前运行：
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
.\QQScreenShot\Bin\QQScreenShotGuard.exe --guard-only
```
也可以直接把一张或多张图片文件拖拽到 `QQScreenShotGuard.exe` 图标上完成一键原地净化。

### 命令行工具 (`QQScreenShotClean.exe`)
```powershell
$cli = ".\QQScreenShot\Bin\QQScreenShotClean.exe"

# 检测图片元数据、尾部载荷及隐写特征（Alpha / LSB 熵值）
& $cli --inspect .\sample.png

# 净化单张图片并校验输出无任何元数据残留
& $cli --clean .\input.png .\output.png --level=standard --verify

# 仅无损剥离元数据（不修改任何像素）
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
| `WatchFolders` | `1` | 实时监控常见目录中新保存的截图 |
| `WatchPaths` | `%DESKTOP%;%PICTURES%;%DOWNLOADS%` | 监控目录列表（分号分隔，支持环境变量） |
| `FilePatterns` | `ScreenShot*;QQ截图*;QQ图片*` | 自动净化的文件名通配符（不区分大小写） |
| `NotifyOnClean` | `1` | 每次自动净化后显示托盘提示 |
| `BackupOriginal` | `0` | 净化前先备份原图至同目录 `.privacy_backup\` |
| `AutoCompatMode` | `1` | 自动为 `QQScreenShot.exe` 配置 `~ WIN8RTM` 兼容模式 |
| `LaunchQQScreenShot` | `1` | 启动守护时自动拉起 `QQScreenShot.exe` |
| `ExitWithQQScreenShot` | `1` | 被拉起的 `QQScreenShot.exe` 退出时同步退出守护 |
| `AllowMicroCrop` | `1` | 允许 `standard`/`strong` 模式微裁 1~2px 以破坏固定网格水印 |

---

## 自动化测试

项目内置 Python 对抗验证套件（覆盖元数据剥离、EOF 载荷、1/2-bit LSB 隐写、Alpha 隐写、±6 对比度屏幕暗水印、Haar DWT + 8×8 DCT 频域盲水印及画质门禁）：

```powershell
python .\tests\verify_purifier.py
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
│   ├── watermark_remover.*     # 6 阶段去隐写/去盲水印管线与文件原子净化
│   ├── clipboard_guard.*       # 剪贴板监听、防循环哈希锁与元数据剥离回写
│   ├── folder_watcher.*        # 重叠 ReadDirectoryChangesW 目录监控与可选备份
│   ├── launcher.*              # WIN8RTM 兼容层自动写入与进程检测拉起
│   ├── tray_app.*              # Win32 托盘盾牌图标、右键菜单与手动批量对话框
│   ├── main_guard.cpp          # QQScreenShotGuard.exe 入口（支持拖放与 --guard-only）
│   └── main_cli.cpp            # QQScreenShotClean.exe CLI 入口
├── scripts/
│   └── DownloadBinaries.ps1    # 一键下载提取原版 QQ 截图运行时文件
├── tests/
│   └── verify_purifier.py      # 7 合 1 对抗性水印/元数据/画质自动化验证套件
├── QQScreenShot/
│   ├── Init.bat                # 兼容模式自动配置与桌面快捷方式创建
│   ├── 使用说明.md              # 中文详细使用说明
│   └── Bin/config.ini          # 统一配置文件（[Global] + [OCR] + [Privacy]）
├── .github/workflows/          # GitHub Actions 自动编译与验证工作流
├── build.ps1 / build.bat       # MinGW C++17 一键编译脚本
└── LICENSE                     # GPL-3.0 开源许可证
```

---

## 致谢与许可证

- 原版 QQ 截图独立提取版基于看雪安全开发者 **0xEEEE** 逆向作品与上游仓库 [insoxin/QQScreenShot](https://github.com/insoxin/QQScreenShot)。
- 本项目新增源码与文档依据上游 [GPL-3.0](./LICENSE) 协议开源。
