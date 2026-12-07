[CmdletBinding()]
param(
    [string]$BuildDirectory = '.build/windows-vs2022',
    [string]$ToolsDirectory = '.temp/dependencies/tools',
    [string]$Repository = $env:GITHUB_REPOSITORY,
    [string]$Tag
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $Repository) { throw 'Specify -Repository OWNER/REPOSITORY for the download URLs' }
if ($Repository -notmatch '^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$') { throw 'Invalid repository name' }
Push-Location $root
try {
    $manifest = Get-Content plugins/MapExplorationSync/manifest.json -Raw | ConvertFrom-Json
    $version = $manifest.version
    if (-not $Tag) { $Tag = "v$version" }
    if ($Tag -cne "v$version") { throw "Tag $Tag must match manifest version v$version" }
    $catalog = Get-Content pluginmaster.json -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
    if ($catalog -isnot [Array] -or $catalog.Count -ne 1) {
        throw 'pluginmaster.json must be an array containing the single plugin built by this repository'
    }
    $entry = $catalog[0]

    $package = Join-Path $BuildDirectory 'packages/MapExplorationSync'
    if (-not (Test-Path (Join-Path $package 'plugin.dll'))) { throw "Plugin package not found: $package" }
    $validator = Join-Path $ToolsDirectory 'cabbird-plugin.exe'
    if (Test-Path $validator) {
        & $validator validate $package
        if ($LASTEXITCODE -ne 0) { throw 'Plugin package validation failed' }
    }

    $output = Join-Path $root 'dist'
    New-Item -ItemType Directory -Force -Path $output | Out-Null
    $archiveName = "$($manifest.id)-$version.zip"
    $archive = Join-Path $output $archiveName
    if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive }
    $stage = Join-Path $root '.temp/release/MapExplorationSync'
    if (Test-Path -LiteralPath $stage) { Remove-Item -Recurse -Force $stage }
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    Copy-Item (Join-Path $package 'plugin.dll') $stage
    Copy-Item (Join-Path $package 'manifest.json') $stage
    foreach ($name in @('assets', 'locales', 'profile')) {
        $source = Join-Path $package $name
        if (Test-Path $source) { Copy-Item -Recurse $source (Join-Path $stage $name) }
    }
    [IO.Compression.ZipFile]::CreateFromDirectory($stage, $archive)
    $download = "https://github.com/$Repository/releases/download/$Tag/$archiveName"
    $entry.Name = $manifest.name
    $entry.InternalName = $manifest.id
    $entry.Version = $version
    $entry.Author = $manifest.author
    $entry.Description = $manifest.description
    $entry.Games = @($manifest.games)
    $entry.ApiMajor = $manifest.api.major
    $entry.RepoUrl = "https://github.com/$Repository"
    $entry.DownloadLinkInstall = $download
    $entry.DownloadLinkUpdate = $download
    ConvertTo-Json -InputObject @($entry) -Depth 8 |
        Set-Content -LiteralPath (Join-Path $output 'pluginmaster.json') -Encoding utf8NoBOM
    Write-Host "Packaged $archive"
} finally {
    Pop-Location
}
