param(
    [string]$Compiler = "g++"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$SrcDir = Join-Path $RepoRoot "src"
$OutDir = Join-Path $RepoRoot "QQScreenShot\Bin"

if (-not (Test-Path $OutDir)) {
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
}

$gxx = Get-Command $Compiler -ErrorAction SilentlyContinue
if (-not $gxx) {
    $candidates = @(
        "C:\msys64\ucrt64\bin\g++.exe",
        "C:\msys64\mingw64\bin\g++.exe",
        "C:\mingw64\bin\g++.exe"
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) {
            $gxx = $c
            break
        }
    }
} else {
    $gxx = $gxx.Source
}

if (-not $gxx) {
    Write-Error "g++ not found. Please install MSYS2/MinGW-w64 (ucrt64/mingw64) and ensure g++ is in PATH."
    exit 1
}

Write-Host "Using compiler: $gxx"

$CommonSources = @(
    (Join-Path $SrcDir "config.cpp"),
    (Join-Path $SrcDir "metadata_stripper.cpp"),
    (Join-Path $SrcDir "gdiplus_codec.cpp"),
    (Join-Path $SrcDir "watermark_remover.cpp")
)

$GuardSources = $CommonSources + @(
    (Join-Path $SrcDir "launcher.cpp"),
    (Join-Path $SrcDir "clipboard_policy.cpp"),
    (Join-Path $SrcDir "clipboard_guard.cpp"),
    (Join-Path $SrcDir "folder_watcher.cpp"),
    (Join-Path $SrcDir "tray_app.cpp"),
    (Join-Path $SrcDir "main_guard.cpp")
)

$CliSources = $CommonSources + @(
    (Join-Path $SrcDir "main_cli.cpp")
)

$CommonFlags = @(
    "-std=c++17",
    "-O2",
    "-Wall",
    "-Wextra",
    "-DUNICODE",
    "-D_UNICODE",
    "-static",
    "-static-libgcc",
    "-static-libstdc++"
)

$Libs = @(
    "-lgdiplus",
    "-lgdi32",
    "-luser32",
    "-lshell32",
    "-ladvapi32",
    "-lcomdlg32",
    "-lole32",
    "-lshlwapi",
    "-lcomctl32",
    "-lbcrypt",
    "-luuid"
)

# Compile the icon + version resource once and link it into both executables.
$windres = Join-Path (Split-Path -Parent $gxx) "windres.exe"
if (-not (Test-Path $windres)) {
    $cmd = Get-Command windres -ErrorAction SilentlyContinue
    if ($cmd) { $windres = $cmd.Source } else { throw "windres not found next to $gxx" }
}
$BuildDir = Join-Path $RepoRoot "build"
if (-not (Test-Path $BuildDir)) {
    New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
}
$ResObj = Join-Path $BuildDir "resources.o"
Write-Host "Compiling resources ..."
Push-Location $SrcDir
try {
    & $windres "resources.rc" "-O" "coff" "-o" $ResObj
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile resources.rc" }
} finally {
    Pop-Location
}
$GuardSources += $ResObj
$CliSources += $ResObj

$GuardExe = Join-Path $OutDir "PureShotGuard.exe"
$CliExe = Join-Path $OutDir "PureShotClean.exe"

Write-Host "Building $GuardExe ..."
& $gxx @CommonFlags "-mwindows" "-municode" @GuardSources "-o" $GuardExe @Libs
if ($LASTEXITCODE -ne 0) { throw "Failed to build PureShotGuard.exe" }

Write-Host "Building $CliExe ..."
& $gxx @CommonFlags "-mconsole" @CliSources "-o" $CliExe @Libs
if ($LASTEXITCODE -ne 0) { throw "Failed to build PureShotClean.exe" }

$UnitDir = Join-Path $RepoRoot "build"
if (-not (Test-Path $UnitDir)) {
    New-Item -ItemType Directory -Path $UnitDir -Force | Out-Null
}
$UnitExe = Join-Path $UnitDir "unit_tests.exe"
$UnitSources = @(
    (Join-Path $RepoRoot "tests\unit_tests.cpp"),
    (Join-Path $SrcDir "clipboard_policy.cpp"),
    (Join-Path $SrcDir "config.cpp")
)
Write-Host "Building $UnitExe ..."
& $gxx @CommonFlags "-mconsole" @UnitSources "-o" $UnitExe @Libs
if ($LASTEXITCODE -ne 0) { throw "Failed to build unit_tests.exe" }

Write-Host "Build succeeded!"
Get-Item $GuardExe, $CliExe | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
