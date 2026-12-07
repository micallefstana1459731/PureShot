@echo off
chcp 65001 >nul
setlocal EnableDelayedExpansion

set "BaseDir=%~dp0"
if "%BaseDir:~-1%"=="\" set "BaseDir=%BaseDir:~0,-1%"
set "BinDir=%BaseDir%\Bin"
set "QQExe=%BinDir%\QQScreenShot.exe"
set "GuardExe=%BinDir%\QQScreenShotGuard.exe"

echo ==================================================
echo   QQScreenShot 隐私保护版 初始化工具
echo ==================================================

if not exist "%QQExe%" (
    echo [提示] 未检测到 Bin\QQScreenShot.exe。
    if exist "%BaseDir%\..\scripts\DownloadBinaries.ps1" (
        set /p "DL=是否自动从 GitHub Release 下载原版运行时文件? (Y/N): "
        if /i "!DL!"=="Y" (
            powershell -NoProfile -ExecutionPolicy Bypass -File "%BaseDir%\..\scripts\DownloadBinaries.ps1"
        )
    )
)

if not exist "%GuardExe%" (
    if exist "%BaseDir%\..\build.bat" (
        echo [提示] 未检测到 Bin\QQScreenShotGuard.exe，尝试本地编译...
        call "%BaseDir%\..\build.bat"
    )
)

if exist "%QQExe%" (
    echo [1/2] 正在为 Bin\QQScreenShot.exe 自动配置 Windows 兼容模式 ^(WIN8RTM^)...
    reg add "HKCU\Software\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\Layers" /v "%QQExe%" /t REG_SZ /d "~ WIN8RTM" /f >nul
    if errorlevel 1 (
        echo [警告] 兼容模式写入失败，可右键 Bin\QQScreenShot.exe 属性手动开启兼容模式。
    ) else (
        echo [成功] 已配置兼容模式，无需手动勾选。
    )
) else (
    echo [警告] 仍缺少 Bin\QQScreenShot.exe，请下载 Release 压缩包并解压到 Bin 目录。
)

set "TargetExe=%GuardExe%"
set "LnkName=QQ截图(隐私保护)"
set "Desc=QQScreenShot with Auto Watermark and Metadata Removal"

if not exist "%TargetExe%" (
    set "TargetExe=%QQExe%"
    set "LnkName=QQ截图"
    set "Desc=QQScreenShot"
)

if exist "%TargetExe%" (
    echo [2/2] 正在创建桌面快捷方式 "%LnkName%.lnk"...
    powershell -NoProfile -ExecutionPolicy Bypass -Command ^
        "$ws = New-Object -ComObject WScript.Shell; " ^
        "$desk = [Environment]::GetFolderPath('Desktop'); " ^
        "$sc = $ws.CreateShortcut((Join-Path $desk '%LnkName%.lnk')); " ^
        "$sc.TargetPath = '%TargetExe%'; " ^
        "$sc.WorkingDirectory = '%BinDir%'; " ^
        "$sc.Description = '%Desc%'; " ^
        "$sc.Save()"
    if errorlevel 1 (
        echo [错误] 桌面快捷方式创建失败！
    ) else (
        echo [成功] 桌面快捷方式创建成功：%LnkName%.lnk
    )
) else (
    echo [错误] 未找到可执行文件，无法创建快捷方式。
)

echo.
pause
endlocal
