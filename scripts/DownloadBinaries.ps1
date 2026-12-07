param(
    [switch]$IncludePaddleOCR,
    [switch]$Force
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$BinDir = Join-Path $RepoRoot "QQScreenShot\Bin"
$TempDir = Join-Path $RepoRoot "build\downloads"

New-Item -ItemType Directory -Path $BinDir -Force | Out-Null
New-Item -ItemType Directory -Path $TempDir -Force | Out-Null

function Find-7Zip {
    $cmd = Get-Command 7z, 7za -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    $paths = @(
        "C:\Program Files\7-Zip\7z.exe",
        "C:\Program Files (x86)\7-Zip\7z.exe",
        "$env:LOCALAPPDATA\Programs\7-Zip\7z.exe"
    )
    foreach ($p in $paths) {
        if (Test-Path $p) { return $p }
    }
    return $null
}

function Expand-SevenZip {
    param(
        [string]$ArchivePath,
        [string]$DestDir,
        [string]$SevenZipPath
    )
    New-Item -ItemType Directory -Path $DestDir -Force | Out-Null
    if ($SevenZipPath) {
        & $SevenZipPath x $ArchivePath "-o$DestDir" -y | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "7z 解压 $ArchivePath 失败" }
        return $true
    }
    $tar = Get-Command tar.exe -ErrorAction SilentlyContinue
    if ($tar) {
        & $tar.Source -xf $ArchivePath -C $DestDir
        if ($LASTEXITCODE -eq 0) { return $true }
    }
    return $false
}

$sevenZip = Find-7Zip
if (-not $sevenZip -and -not (Get-Command tar.exe -ErrorAction SilentlyContinue)) {
    Write-Warning "未检测到 7-Zip (7z.exe) 或支持 .7z 的 tar.exe。脚本将仅下载压缩包到 $TempDir，请手动解压。"
}

$mainArchive = Join-Path $TempDir "QQScreenShotV3.0.7z"
$mainUrl = "https://github.com/insoxin/QQScreenShot/releases/download/3.0/QQScreenShotV3.0.7z"
$targetExe = Join-Path $BinDir "QQScreenShot.exe"

if ((Test-Path $targetExe) -and -not $Force) {
    Write-Host "QQScreenShot.exe 已存在于 $BinDir，跳过下载（使用 -Force 可强制重新下载）。"
} else {
    Write-Host "正在下载 QQScreenShotV3.0.7z ..."
    Invoke-WebRequest -Uri $mainUrl -OutFile $mainArchive -UseBasicParsing
    $extractDir = Join-Path $TempDir "extract_main"
    if (Test-Path $extractDir) { Remove-Item -Recurse -Force $extractDir }
    if (Expand-SevenZip -ArchivePath $mainArchive -DestDir $extractDir -SevenZipPath $sevenZip) {
        $srcRoot = Join-Path $extractDir "QQScreenShot"
        if (-not (Test-Path $srcRoot)) { $srcRoot = $extractDir }
        $dstRoot = Join-Path $RepoRoot "QQScreenShot"
        Get-ChildItem -Path $srcRoot -Recurse -File | ForEach-Object {
            $rel = $_.FullName.Substring($srcRoot.Length).TrimStart('\', '/')
            $dstFile = Join-Path $dstRoot $rel
            if (-not (Test-Path $dstFile)) {
                $dstParent = Split-Path -Parent $dstFile
                if (-not (Test-Path $dstParent)) {
                    New-Item -ItemType Directory -Path $dstParent -Force | Out-Null
                }
                Copy-Item -Path $_.FullName -Destination $dstFile -Force
            }
        }
        Write-Host "已将缺失的原版运行时文件提取至 $dstRoot"
    }
}

if ($IncludePaddleOCR) {
    $ocrArchive = Join-Path $TempDir "ocr_systemV2.7z"
    $ocrUrl = "https://github.com/insoxin/QQScreenShot/releases/download/3.0/ocr_systemV2.7z"
    $ocrDir = Join-Path $BinDir "ocr_system"
    if (-not (Test-Path $ocrDir) -or $Force) {
        Write-Host "正在下载 ocr_systemV2.7z ..."
        Invoke-WebRequest -Uri $ocrUrl -OutFile $ocrArchive -UseBasicParsing
        if (Expand-SevenZip -ArchivePath $ocrArchive -DestDir $ocrDir -SevenZipPath $sevenZip) {
            Write-Host "已将 PaddleOCR 组件提取至 $ocrDir"
        }
    }
}

Write-Host "完成。如需自动配置兼容模式与桌面快捷方式，请运行 QQScreenShot\Init.bat"
