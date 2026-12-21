<#
  Teams-to-HDMIOutput-Tool - Windows build script
  Uses only installed tools: Visual Studio Build Tools 2022 (MSVC x64), Qt 6 (msvc2022_64, MinGW as fallback),
  CMake, Ninja, Inno Setup 7. Qt kit is detected automatically (MSVC preferred), or set with -QtDir.

  Usage (PowerShell):
    .\build.ps1                       # build, test, deploy, create installer
    .\build.ps1 -QtDir C:\Qt\6.8.3\msvc2022_64
    .\build.ps1 -SkipInstaller        # only build + deploy to dist\stage
    .\build.ps1 -Clean                # fresh build folder
    .\build.ps1 -KeepOld              # do not delete older release folders
    .\build.ps1 -SkipScreenshots      # do not renew the manual screenshots (web\...\manual)

  Result (upload this folder to www.habster.ch/Teams-to-HDMIOutput-Tool/releases/):
    releases\<version>\Teams-to-HDMIOutput-Tool-<version>.exe
    releases\<version>\RELEASE_NOTES.txt
    releases\<version>\latest.json
    releases\<version>\habster-teams-hdmi-output-<module version>.tgz (Companion module, if packaged)
  Older release folders, build\ and dist\ are deleted after a successful build.
  The version is set in CMakeLists.txt (project VERSION), the notes in RELEASE_NOTES.txt.
#>
param(
    [string]$QtDir = $env:QTDIR,
    [switch]$SkipInstaller,
    [switch]$SkipTests,
    [switch]$Clean,
    [switch]$KeepOld,
    [switch]$SkipScreenshots
)
$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot
$Build = Join-Path $Root 'build'
$Dist = Join-Path $Root 'dist'
$Stage = Join-Path $Dist 'stage'
$Releases = Join-Path $Root 'releases'
$Work = $null
$BaseUrl = 'https://www.habster.ch/Teams-to-HDMIOutput-Tool'

function Step($msg) { Write-Host "`n=== $msg" -ForegroundColor Cyan }
function Fail($msg) { Write-Host "FEHLER / ERROR: $msg" -ForegroundColor Red; exit 1 }

# ---------------------------------------------------------------- work folder without spaces
# Qt's translation and resource tools break on paths with spaces (e.g. "CLAUDE AI"), so the
# sources are mirrored to a folder without spaces and built there. Results come back to releases\.
$Src = $Root
if ($Root -match '\s') {
    $Work = Join-Path $env:LOCALAPPDATA 'Teams-to-HDMIOutput-Tool-build'
    if ($Work -match '\s') { $Work = Join-Path $env:SystemDrive 'Teams-to-HDMIOutput-Tool-build' }
    $Src = Join-Path $Work 'src'
    $Build = Join-Path $Work 'build'
    $Dist = Join-Path $Work 'dist'
    $Stage = Join-Path $Dist 'stage'
    Step "Mirror sources to $Src (project path contains spaces)"
    & robocopy $Root $Src /MIR /NFL /NDL /NJH /NJS /NP /XD build dist releases .git node_modules /XF *.user | Out-Null
    if ($LASTEXITCODE -ge 8) { Fail "robocopy failed ($LASTEXITCODE)" }
}

# ---------------------------------------------------------------- Qt (MSVC preferred, MinGW otherwise)
Step 'Qt 6'
function Find-Qt($pattern) {
    $c = @()
    foreach ($base in @('C:\Qt', "$env:USERPROFILE\Qt", 'D:\Qt')) {
        if (Test-Path $base) {
            $c += Get-ChildItem $base -Directory -Filter '6.*' -ErrorAction SilentlyContinue |
                ForEach-Object { Get-ChildItem $_.FullName -Directory -Filter $pattern -ErrorAction SilentlyContinue } |
                Where-Object { Test-Path (Join-Path $_.FullName 'bin\windeployqt.exe') }
        }
    }
    return $c | Sort-Object { [version]($_.Parent.Name -replace '[^0-9.]', '') } -Descending | Select-Object -First 1
}
if (-not $QtDir) {
    $q = Find-Qt 'msvc20*_64'
    if (-not $q) { $q = Find-Qt 'mingw*_64' }
    if ($q) { $QtDir = $q.FullName }
}
if (-not $QtDir -or -not (Test-Path (Join-Path $QtDir 'bin\windeployqt.exe'))) {
    Fail 'Qt 6 not found (msvc20xx_64 or mingw_64). Use -QtDir C:\Qt\6.x.y\<kit>'
}
$Kit = if ((Split-Path $QtDir -Leaf) -like 'mingw*') { 'mingw' } else { 'msvc' }
Write-Host "Qt: $QtDir ($Kit)"
$env:PATH = "$QtDir\bin;$env:PATH"

# ---------------------------------------------------------------- compiler
if ($Kit -eq 'msvc') {
    Step 'Visual Studio C++ (MSVC x64)'
    if (-not $env:VCINSTALLDIR) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (-not (Test-Path $vswhere)) { Fail 'vswhere.exe not found - are the VS Build Tools installed?' }
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        # Insiders/Preview editions are only listed with -prerelease
        if (-not $vs) { $vs = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath }
        if (-not $vs) { Fail 'No Visual Studio installation with C++ tools (MSVC x64) found.' }
        $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
        cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
            if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
        }
        Write-Host "MSVC: $vs"
    }
} else {
    Step 'MinGW (shipped with Qt)'
    $qtRoot = Split-Path (Split-Path $QtDir)
    $mingw = Get-ChildItem (Join-Path $qtRoot 'Tools') -Directory -Filter 'mingw*_64' -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending | Select-Object -First 1
    if (-not $mingw) { Fail "MinGW compiler not found in $qtRoot\Tools" }
    $env:PATH = "$($mingw.FullName)\bin;$env:PATH"
    Write-Host "MinGW: $($mingw.FullName)"
}

# ---------------------------------------------------------------- CMake / Ninja
Step 'CMake / Ninja'
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
$ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source
if ((-not $cmake -or -not $ninja) -and $env:DevEnvDir) {
    # Visual Studio ships CMake and Ninja as well
    $vsCmake = Join-Path $env:DevEnvDir 'CommonExtensions\Microsoft\CMake'
    if (Test-Path $vsCmake) { $env:PATH = "$env:PATH;$vsCmake\CMake\bin;$vsCmake\Ninja" }
}
if (-not $ninja) {
    # Qt installs its own Ninja/CMake under Tools
    $qtRoot = Split-Path (Split-Path $QtDir)
    foreach ($d in @("$qtRoot\Tools\Ninja", "$qtRoot\Tools\CMake_64\bin")) { if (Test-Path $d) { $env:PATH = "$env:PATH;$d" } }
}
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
$ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source
if (-not $cmake) { Fail 'cmake not found in PATH' }
if (-not $ninja) { Fail 'ninja not found in PATH' }
Write-Host "cmake: $cmake`nninja: $ninja"

# ---------------------------------------------------------------- configure + build
if ($Clean -and (Test-Path $Build)) { Remove-Item $Build -Recurse -Force }
Step 'Configure'
& cmake -S $Src -B $Build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$QtDir"
if ($LASTEXITCODE) { Fail 'CMake configure failed' }
Step 'Build'
& cmake --build $Build --config Release
if ($LASTEXITCODE) { Fail 'Build failed' }

if (-not $SkipTests) {
    Step 'Tests'
    & ctest --test-dir $Build --output-on-failure
    if ($LASTEXITCODE) { Fail 'Tests failed' }
}

# ---------------------------------------------------------------- deploy
Step 'Deploy (dist\stage)'
if (Test-Path $Stage) { Remove-Item $Stage -Recurse -Force }
& cmake --install $Build --prefix $Stage
if ($LASTEXITCODE) { Fail 'cmake --install failed' }
# Qt DLLs next to the exe (dynamic linking, LGPL). MSVC runtime comes from CMake install.
$exe = Join-Path $Stage 'Teams-to-HDMIOutput-Tool.exe'
if (-not (Test-Path (Join-Path $Stage 'TeamsHdmiOutputDevice.dll'))) { Fail 'TeamsHdmiOutputDevice.dll missing in the staging folder' }
# keeps the TLS plugin (schannel) for the HTTPS update check
# MSVC runtime comes from CMake (InstallRequiredSystemLibraries); MinGW runtime from windeployqt
$rt = if ($Kit -eq 'msvc') { '--no-compiler-runtime' } else { '--compiler-runtime' }
& windeployqt --release $rt --no-system-d3d-compiler --no-opengl-sw `
    --no-quick-import --skip-plugin-types qmltooling,generic $exe
if ($LASTEXITCODE) {
    Write-Host 'windeployqt: retry with default options' -ForegroundColor Yellow
    & windeployqt --release $rt $exe
    if ($LASTEXITCODE) { Fail 'windeployqt failed' }
}
# Qt licence text for LGPL compliance
$qtLicense = Get-ChildItem (Split-Path (Split-Path $QtDir)) -Recurse -Filter 'LICENSE.LGPL*' -ErrorAction SilentlyContinue | Select-Object -First 1
if ($qtLicense) { Copy-Item $qtLicense.FullName (Join-Path $Stage 'LICENSE.Qt-LGPL3.txt') }
else { Write-Host 'Note: Qt LGPL licence text not found locally - THIRD_PARTY_NOTICES.txt links to it.' -ForegroundColor Yellow }

# ---------------------------------------------------------------- manual screenshots (web page)
if (-not $SkipScreenshots -and -not (Test-Path (Join-Path $QtDir 'plugins\platforms\qoffscreen.dll'))) {
    # without the offscreen plugin Qt would show "no Qt platform plugin" error dialogs on the desktop
    Write-Host 'Note: Qt offscreen plugin not found - manual screenshots skipped' -ForegroundColor Yellow
    $SkipScreenshots = $true
}
if (-not $SkipScreenshots) {
    Step 'Manual screenshots (web\Teams-to-HDMIOutput-Tool\manual)'
    $manual = Join-Path $Root 'web\Teams-to-HDMIOutput-Tool\manual'
    New-Item -ItemType Directory -Force -Path $manual | Out-Null
    # render without opening visible windows on the build PC
    $prevQpa = $env:QT_QPA_PLATFORM
    $env:QT_QPA_PLATFORM = 'offscreen'
    # windeployqt only ships qwindows.dll; offscreen comes from the Qt kit and needs the Windows fonts
    $env:QT_QPA_PLATFORM_PLUGIN_PATH = Join-Path $QtDir 'plugins\platforms'
    $env:QT_QPA_FONTDIR = Join-Path $env:WINDIR 'Fonts'
    foreach ($l in @('de', 'en')) {
        foreach ($shot in @(@('--screenshot', "main_$l.png"), @('--screenshot-settings', "settings_$l.png"))) {
            $file = Join-Path $manual $shot[1]
            $p = Start-Process -FilePath $exe -ArgumentList @('--lang', $l, '--no-update-check', $shot[0], "`"$file`"") -PassThru -Wait
            if (-not (Test-Path $file)) { Write-Host "Note: screenshot $($shot[1]) was not created" -ForegroundColor Yellow }
        }
    }
    $env:QT_QPA_PLATFORM = $prevQpa
    Remove-Item Env:QT_QPA_PLATFORM_PLUGIN_PATH, Env:QT_QPA_FONTDIR -ErrorAction SilentlyContinue
}

# ---------------------------------------------------------------- version + release notes
$version = (Select-String -Path (Join-Path $Root 'CMakeLists.txt') -Pattern 'project\(TeamsToHdmiOutputTool VERSION ([0-9.]+)').Matches[0].Groups[1].Value
$notesFile = Join-Path $Root 'RELEASE_NOTES.txt'
$allNotes = [IO.File]::ReadAllText($notesFile, [Text.Encoding]::UTF8)
# section "## <version> (<date>)" up to the next "## "
$m = [regex]::Match($allNotes, '(?ms)^## ' + [regex]::Escape($version) + '\s*\(([^)]*)\)[ \t]*\r?$(.*?)(?=^## |\z)')
if (-not $m.Success) { Fail "RELEASE_NOTES.txt has no section '## $version (date)'" }
$date = $m.Groups[1].Value.Trim()
$section = $m.Groups[2].Value
function NotesFor($lang) {
    $mm = [regex]::Match($section, '(?ms)^\[' + $lang + '\][ \t]*\r?$(.*?)(?=^\[[a-z]{2}\]|\z)')
    if ($mm.Success) { return $mm.Groups[1].Value.Trim() } else { return '' }
}
$notesDe = NotesFor 'de'
$notesEn = NotesFor 'en'

if ($SkipInstaller) { Write-Host "`nDone: $exe" -ForegroundColor Green; exit 0 }

# ---------------------------------------------------------------- installer
Step 'Inno Setup'
$iscc = (Get-Command iscc -ErrorAction SilentlyContinue).Source
if (-not $iscc) {
    foreach ($p in @("$env:ProgramFiles\Inno Setup 7\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 7\ISCC.exe",
                     "$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe",
                     "$env:ProgramFiles\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe")) {
        if (Test-Path $p) { $iscc = $p; break }
    }
}
if (-not $iscc) { Fail 'ISCC.exe (Inno Setup) not found' }
$out = Join-Path $Releases $version
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Path $out | Out-Null
& $iscc "/DAppVersion=$version" "/DSourceDir=$Stage" "/DOutDir=$out" (Join-Path $Src 'installer\Teams-to-HDMIOutput-Tool.iss')
if ($LASTEXITCODE) { Fail 'Inno Setup failed' }
$setupName = "Teams-to-HDMIOutput-Tool-$version.exe"
$setup = Join-Path $out $setupName
if (-not (Test-Path $setup)) { Fail "$setupName was not created" }

# ---------------------------------------------------------------- release folder content
Step "Release folder releases\$version"
$utf8 = New-Object System.Text.UTF8Encoding($false)
$txt = "Teams-to-HDMIOutput-Tool $version ($date)`r`n`r`n[Deutsch]`r`n$notesDe`r`n`r`n[English]`r`n$notesEn`r`n"
[IO.File]::WriteAllText((Join-Path $out 'RELEASE_NOTES.txt'), $txt, $utf8)
$info = [ordered]@{
    name    = 'Teams-to-HDMIOutput-Tool'
    version = $version
    date    = $date
    file    = $setupName
    url     = "$BaseUrl/index.php?download=$version"
    size    = (Get-Item $setup).Length
    sha256  = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLower()
    notes   = [ordered]@{ de = $notesDe; en = $notesEn }
}
[IO.File]::WriteAllText((Join-Path $out 'latest.json'), ($info | ConvertTo-Json -Depth 4), $utf8)
# Bitfocus Companion module, packaged with "npm run package" in its folder (not built here: needs npm downloads)
$companion = Get-ChildItem (Join-Path $Root 'companion-module-teams-hdmi-output') -Filter 'habster-teams-hdmi-output-*.tgz' -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime | Select-Object -Last 1
if ($companion) { Copy-Item $companion.FullName $out; Write-Host "Companion module: $($companion.Name)" }
else { Write-Host 'Note: no packaged Companion module (companion-module-teams-hdmi-output\*.tgz) - not in this release.' -ForegroundColor Yellow }

# ---------------------------------------------------------------- cleanup
if (-not $KeepOld) {
    Step 'Cleanup (old versions, build and staging folders)'
    Get-ChildItem $Releases -Directory | Where-Object { $_.Name -ne $version } | ForEach-Object {
        Write-Host "delete releases\$($_.Name)"; Remove-Item $_.FullName -Recurse -Force }
    foreach ($d in @($Build, $Dist)) { if (Test-Path $d) { Remove-Item $d -Recurse -Force } }
    if ($Work -and (Test-Path $Work)) { Remove-Item $Work -Recurse -Force }
}
Write-Host "`nDone. Upload this folder to $BaseUrl/releases/:" -ForegroundColor Green
Get-ChildItem $out | ForEach-Object { Write-Host ("  {0,-40} {1,12:N0} bytes" -f $_.Name, $_.Length) }
