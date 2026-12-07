param(
    [string]$CabbirdRoot = "",
    [string]$APbetterMapPath = ""
)

$ErrorActionPreference = "Stop"
$fail = 0
function Check([string]$name, [bool]$ok, [string]$detail = "") {
    if ($ok) { Write-Host "[PASS] $name $detail" -ForegroundColor Green }
    else { Write-Host "[FAIL] $name $detail" -ForegroundColor Red; $script:fail++ }
}

if (-not $CabbirdRoot) {
    $running = Get-Process -Name "CabbirdLauncher" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($running -and $running.Path) { $CabbirdRoot = Split-Path -Parent $running.Path }
}
if ($CabbirdRoot -and (Test-Path (Join-Path $CabbirdRoot "Cabbird\plugins"))) {
    $CabbirdRoot = Join-Path $CabbirdRoot "Cabbird"
}
Check "CabbirdRoot" ([bool]($CabbirdRoot -and (Test-Path (Join-Path $CabbirdRoot "plugins")))) $CabbirdRoot

$plugin = Join-Path $CabbirdRoot "plugins\MapExplorationSync"
Check "plugin.dll" (Test-Path (Join-Path $plugin "plugin.dll"))
Check "manifest.json" (Test-Path (Join-Path $plugin "manifest.json"))
if (Test-Path (Join-Path $plugin "manifest.json")) {
    $manifest = Get-Content -Raw (Join-Path $plugin "manifest.json") | ConvertFrom-Json
    Check "manifest id" ($manifest.id -eq "io.github.yyyy52.map-exploration-sync") $manifest.version
$crt = Join-Path $env:WINDIR "System32\vcruntime140.dll"
Check "VC++ 2015-2022 x64 runtime" (Test-Path $crt) $crt
}

$configPath = Join-Path $CabbirdRoot "state\plugins\io.github.yyyy52.map-exploration-sync\apmap-config.json"
$configured = ""
if (Test-Path $configPath) {
    $config = Get-Content -Raw $configPath | ConvertFrom-Json
    $configured = [string]$config.apbettermap_path
}
if (-not $APbetterMapPath) { $APbetterMapPath = $configured }

$apRoot = $null
if ($APbetterMapPath) {
    $candidate = (Resolve-Path $APbetterMapPath -ErrorAction SilentlyContinue)
    if ($candidate) {
        $p = $candidate.Path
        if (Test-Path (Join-Path $p "data\user.json")) { $apRoot = $p }
        elseif (Test-Path (Join-Path $p "APbetterMap\data\user.json")) { $apRoot = Join-Path $p "APbetterMap" }
        elseif ((Split-Path -Leaf $p) -eq "user.json") { $apRoot = Split-Path -Parent (Split-Path -Parent $p) }
    }
}
Check "APbetterMap data/user.json" ([bool]($apRoot -and (Test-Path (Join-Path $apRoot "data\user.json")))) $apRoot

if ($apRoot) {
    $userPath = Join-Path $apRoot "data\user.json"
    $lanPath = Join-Path $apRoot "data\lan.json"
    Check "data/lan.json" (Test-Path $lanPath)
    if (Test-Path $lanPath) {
        $lan = Get-Content -Raw $lanPath | ConvertFrom-Json
        Check "sync token" ([bool]$lan.token)
        if ($lan.token) {
            $port = 8765
            $rawUser = Get-Content -Raw $userPath
            $portMatch = [regex]::Match($rawUser, '"lan"\s*:\s*\{[^}]*"port"\s*:\s*(\d+)')
            if ($portMatch.Success) { $port = [int]$portMatch.Groups[1].Value }
            try {
                $response = Invoke-WebRequest -UseBasicParsing -TimeoutSec 5 `
                    -Uri "http://127.0.0.1:$port/api/state?k=$($lan.token)"
                Check "APbetterMap API" ($response.StatusCode -eq 200) "HTTP $($response.StatusCode) port $port"
            } catch {
                Check "APbetterMap API" $false "连接失败：$($_.Exception.Message)"
            }
        }
    }
}

if ($fail -eq 0) { Write-Host "`n全部检查通过。" -ForegroundColor Green }
else { Write-Host "`n有 $fail 项失败，请把上面的输出发回来。" -ForegroundColor Yellow; exit 1 }
