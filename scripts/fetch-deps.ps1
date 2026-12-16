# Downloads build/runtime dependencies into .\deps (idempotent).
#   deps\vlc      VLC 3.0.x win64 (sdk\include, sdk\lib, libvlc*.dll, plugins\)
#   deps\json     nlohmann/json single header
#   deps\node     portable Node.js (bundled with the app for the EPG grabber)
#   deps\epg      iptv-org/epg grabber at a pinned commit with node_modules
param(
    [string]$VlcVersion  = '3.0.24',
    [string]$NodeVersion = 'v26.15.0',
    [string]$JsonVersion = 'v3.12.0',
    [string]$EpgCommit   = ''          # empty = current master (recorded in deps\epg.commit)
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path -Parent $PSScriptRoot
$deps = Join-Path $root 'deps'
$dl   = Join-Path $deps '_downloads'
New-Item -ItemType Directory -Force $deps, $dl | Out-Null

function Get-File([string]$url, [string]$dest) {
    if (-not (Test-Path $dest)) {
        Write-Host "Downloading $url"
        Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile "$dest.part"
        Move-Item "$dest.part" $dest
    }
}
function Get-Text([string]$url) {
    $c = (Invoke-WebRequest -UseBasicParsing -Uri $url).Content
    if ($c -is [byte[]]) { return [Text.Encoding]::UTF8.GetString($c) }
    return [string]$c
}
function Assert-Sha256([string]$file, [string]$expected) {
    $actual = (Get-FileHash -Algorithm SHA256 $file).Hash
    if ($actual -ne $expected.Trim().ToUpper()) {
        Remove-Item $file
        throw "SHA256 mismatch for $file"
    }
}

# --- VLC -------------------------------------------------------------------
$vlcDir = Join-Path $deps 'vlc'
if (-not (Test-Path (Join-Path $vlcDir 'sdk\include\vlc\vlc.h'))) {
    $base = "https://download.videolan.org/pub/videolan/vlc/$VlcVersion/win64"
    # The .7z (unlike the .zip) contains sdk\include and sdk\lib. Windows' bsdtar reads 7z.
    $zip  = Join-Path $dl "vlc-$VlcVersion-win64.7z"
    Get-File "$base/vlc-$VlcVersion-win64.7z" $zip
    $sha = (Get-Text "$base/vlc-$VlcVersion-win64.7z.sha256").Split(' ')[0]
    Assert-Sha256 $zip $sha
    $tmp = Join-Path $dl 'vlc-x'
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    New-Item -ItemType Directory $tmp | Out-Null
    tar -xf $zip -C $tmp
    if ($LASTEXITCODE) { throw 'VLC extract failed' }
    if (Test-Path $vlcDir) { Remove-Item -Recurse -Force $vlcDir }
    Move-Item (Join-Path $tmp "vlc-$VlcVersion") $vlcDir
    Remove-Item -Recurse -Force $tmp
}

# --- nlohmann/json ---------------------------------------------------------
$jsonDir = Join-Path $deps 'json\nlohmann'
New-Item -ItemType Directory -Force $jsonDir | Out-Null
Get-File "https://github.com/nlohmann/json/releases/download/$JsonVersion/json.hpp" (Join-Path $jsonDir 'json.hpp')
# Compiled into the exe, so its MIT notice ships with the installer.
Get-File "https://raw.githubusercontent.com/nlohmann/json/$JsonVersion/LICENSE.MIT" (Join-Path $deps 'json\LICENSE.MIT')

# --- miniz (gzip for .xml.gz guides) ---------------------------------------
$minizDir = Join-Path $deps 'miniz'
if (-not (Test-Path (Join-Path $minizDir 'miniz.h'))) {
    $zip = Join-Path $dl 'miniz.zip'
    Get-File 'https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip' $zip
    Expand-Archive -Force $zip $minizDir
}

# --- Node ------------------------------------------------------------------
$nodeDir = Join-Path $deps 'node'
if (-not (Test-Path (Join-Path $nodeDir 'node.exe'))) {
    $name = "node-$NodeVersion-win-x64"
    $zip  = Join-Path $dl "$name.zip"
    Get-File "https://nodejs.org/dist/$NodeVersion/$name.zip" $zip
    $sums = Get-Text "https://nodejs.org/dist/$NodeVersion/SHASUMS256.txt"
    $line = ($sums -split "`n") | Where-Object { $_ -match "\s$name\.zip$" }
    Assert-Sha256 $zip ($line -split '\s+')[0]
    $tmp = Join-Path $dl 'node-x'
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    Expand-Archive $zip $tmp
    if (Test-Path $nodeDir) { Remove-Item -Recurse -Force $nodeDir }
    Move-Item (Join-Path $tmp $name) $nodeDir
    Remove-Item -Recurse -Force $tmp
}

# --- iptv-org/epg grabber --------------------------------------------------
$epgDir = Join-Path $deps 'epg'
if (-not (Test-Path (Join-Path $epgDir 'node_modules'))) {
    if (-not (Test-Path $epgDir)) {
        git clone --depth 50 -b master https://github.com/iptv-org/epg.git $epgDir
        if ($LASTEXITCODE) { throw 'git clone failed' }
    }
    if ($EpgCommit) { git -C $epgDir checkout -q $EpgCommit; if ($LASTEXITCODE) { throw 'checkout failed' } }
    git -C $epgDir rev-parse HEAD | Set-Content (Join-Path $deps 'epg.commit')
    $env:PATH = "$nodeDir;$env:PATH"
    Push-Location $epgDir
    try {
        & (Join-Path $nodeDir 'npm.cmd') ci --no-audit --no-fund
        if ($LASTEXITCODE) { throw 'npm ci failed' }
    } finally { Pop-Location }
}

Write-Host 'Dependencies ready.'
