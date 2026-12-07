param(
    [string]$CabbirdRoot = "",
    [string]$APbetterMapPath = "",
    [switch]$NoValidate
)

$ErrorActionPreference = "Stop"
$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$package = Join-Path $scriptRoot "MapExplorationSync"
if (-not (Test-Path (Join-Path $package "plugin.dll"))) {
    throw "安装包不完整：缺少 MapExplorationSync\plugin.dll。请从解压后的完整目录运行本脚本。"
}

function Find-CabbirdRoot {
    param([string]$Hint)
    if ($Hint) {
        $candidate = (Resolve-Path $Hint).Path
        if (Test-Path (Join-Path $candidate "plugins")) { return $candidate }
        $nested = Join-Path $candidate "Cabbird"
        if (Test-Path (Join-Path $nested "plugins")) { return $nested }
        throw "指定的 CabbirdRoot 下没有 plugins 目录：$candidate"
    }
    $running = Get-Process -Name "CabbirdLauncher" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($running -and $running.Path) {
        $parent = Split-Path -Parent $running.Path
        if (Test-Path (Join-Path $parent "plugins")) { return $parent }
        $nested = Join-Path $parent "Cabbird"
        if (Test-Path (Join-Path $nested "plugins")) { return $nested }
    }
    $candidates = @(
        (Join-Path $env:LOCALAPPDATA "Cabbird"),
        (Join-Path $env:USERPROFILE "Cabbird"),
        "C:\Cabbird", "D:\Cabbird", "E:\Cabbird",
        "C:\AzurPromilia-catalog\Cabbird"
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path (Join-Path $candidate "plugins"))) { return $candidate }
    }
    throw "没有自动找到 Cabbird 安装目录。请重新运行：Install.ps1 -CabbirdRoot `"E:\path\to\Cabbird`""
}

$cab = Find-CabbirdRoot -Hint $CabbirdRoot
$target = Join-Path $cab "plugins\MapExplorationSync"
if (Test-Path $target) {
    $backupRoot = Join-Path $cab "plugin-backups"
    New-Item -ItemType Directory -Force -Path $backupRoot | Out-Null
    $backup = Join-Path $backupRoot "MapExplorationSync-$(Get-Date -Format yyyyMMdd-HHmmss)"
    Copy-Item -Recurse -Force $target $backup
    Write-Host "已备份旧版本：$backup"
}
New-Item -ItemType Directory -Force -Path $target | Out-Null
Copy-Item -Recurse -Force (Join-Path $package "*") $target
Write-Host "插件已安装：$target"

if ($APbetterMapPath) {
    $ap = (Resolve-Path $APbetterMapPath).Path
    $state = Join-Path $cab "state\plugins\io.github.yyyy52.map-exploration-sync"
    New-Item -ItemType Directory -Force -Path $state | Out-Null
    $config = [ordered]@{ apbettermap_path = $ap; port = 0 }
    $config | ConvertTo-Json | Set-Content -Encoding UTF8 (Join-Path $state "apmap-config.json")
    Write-Host "已写入 APbetterMap 路径：$ap"
} else {
    Write-Host "未指定 APbetterMapPath；插件启动后会自动搜索，也可以在插件窗口里手动填写。"
}

if (-not $NoValidate) {
    $validators = @(
        (Join-Path $cab "..\cabbird-tools\cabbird-plugin.exe"),
        (Join-Path $cab "cabbird-plugin.exe"),
        (Join-Path $cab "..\cabbird-plugin.exe")
    )
    $validator = $validators | Where-Object { Test-Path $_ } | Select-Object -First 1
    if ($validator) {
        & $validator validate $target
        if ($LASTEXITCODE -ne 0) { throw "cabbird-plugin validate 失败。" }
    } else {
        Write-Host "未找到 cabbird-plugin.exe，跳过 validate。"
    }
}

$crt = Join-Path $env:WINDIR "System32\vcruntime140.dll"
if (-not (Test-Path $crt)) {
    Write-Host "注意：未检测到 VC++ 2015-2022 x64 运行库。请安装 Microsoft Visual C++ Redistributable（x64）后再启动游戏。" -ForegroundColor Yellow
}
Write-Host ""
Write-Host "安装完成。启动游戏和 APbetterMap 后："
Write-Host "  1. 在 APbetterMap 开启手机同步"
Write-Host "  2. 在 APbetterMap 图层页开启需要同步的类别"
Write-Host "  3. 打开 Cabbird 插件“地图探索同步”，点“重新检测连接”"
Write-Host "  4. 进入大地图野外，点“扫描当前地图”"
