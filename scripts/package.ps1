# Builds Release, runs tests, stages the runtime tree and compiles the installer.
#   dist\stage\                 what gets installed
#   dist\IPTVViewer-Setup-*.exe the installer
param([switch]$SkipTests)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$deps = Join-Path $root 'deps'
$stage = Join-Path $root 'dist\stage'

function Find-CMake {
    $c = Get-Command cmake -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    foreach ($vs in (& $vswhere -all -prerelease -products * -property installationPath)) {
        $p = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        if (Test-Path $p) { return $p }
    }
    throw 'cmake not found (install VS Build Tools with C++ CMake tools)'
}
function Find-Iscc {
    foreach ($p in @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
                     "$env:ProgramFiles\Inno Setup 6\ISCC.exe")) { if (Test-Path $p) { return $p } }
    $c = Get-Command iscc -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    throw 'ISCC.exe not found: winget install JRSoftware.InnoSetup'
}

if (-not (Test-Path "$deps\vlc\sdk\include\vlc\vlc.h")) { & "$PSScriptRoot\fetch-deps.ps1" }

$cmake = Find-CMake
Push-Location $root
try {
    & $cmake --preset vs -DIPTV_BUILD_APP=ON | Out-Host
    if ($LASTEXITCODE) { throw 'configure failed' }
    & $cmake --build --preset release | Out-Host
    if ($LASTEXITCODE) { throw 'build failed' }
    if (-not $SkipTests) {
        & "$root\build\Release\iptv_tests.exe"
        if ($LASTEXITCODE) { throw 'tests failed' }
    }
} finally { Pop-Location }

Write-Host 'Staging...'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null
$bin = "$root\build\Release"
Copy-Item "$bin\IPTVViewer.exe", "$bin\libvlc.dll", "$bin\libvlccore.dll" $stage
robocopy "$bin\plugins" "$stage\plugins" /E /NFL /NDL /NJH /NJS /NP | Out-Null
New-Item -ItemType Directory -Force "$stage\epg" | Out-Null
Copy-Item "$deps\node\node.exe" "$stage\epg\node.exe"
# Grabber: everything needed to run `grab`, minus VCS/tests/CI.
robocopy "$deps\epg" "$stage\epg\grabber" /E /NFL /NDL /NJH /NJS /NP /XD .git .github .husky tests .vscode | Out-Null
if ($LASTEXITCODE -ge 8) { throw 'robocopy failed' }
Copy-Item "$deps\epg.commit" "$stage\epg\grabber.commit"
# Licenses
New-Item -ItemType Directory -Force "$stage\licenses" | Out-Null
Copy-Item "$deps\vlc\COPYING.txt" "$stage\licenses\VLC-COPYING.txt" -ErrorAction SilentlyContinue
Copy-Item "$deps\node\LICENSE" "$stage\licenses\Node-LICENSE.txt" -ErrorAction SilentlyContinue
Copy-Item "$deps\epg\LICENSE" "$stage\licenses\iptv-org-epg-LICENSE.txt" -ErrorAction SilentlyContinue
Copy-Item "$deps\miniz\LICENSE" "$stage\licenses\miniz-LICENSE.txt" -ErrorAction SilentlyContinue

$iscc = Find-Iscc
Write-Host 'Compiling installer...'
& $iscc /Q "$root\installer\IPTVViewer.iss"
if ($LASTEXITCODE) { throw 'installer build failed' }
Get-ChildItem "$root\dist\IPTVViewer-Setup-*.exe" | Select-Object Name, @{n='MB';e={[math]::Round($_.Length/1MB,1)}}
