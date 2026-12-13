# FluidHead release package for Windows: build, stage (Qt, VC runtime,
# licenses), optionally sign, and compile the installer.
#
#   pwsh scripts\package.ps1
#   $env:FLUIDHEAD_SIGN_THUMBPRINT = '<thumbprint>'; pwsh scripts\package.ps1   # signed
#
# Signing uses a code signing certificate in the current user's store (for a
# cloud key, its desktop client must be signed in).
[CmdletBinding()]
param(
    [string]$QtRoot = $(if ($env:QT_ROOT) { $env:QT_ROOT } else { 'C:\Qt-oss\6.8.3\msvc2022_64' })
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# --- version from CMakeLists.txt
$version = (Select-String -Path CMakeLists.txt -Pattern '^project\(FluidHead VERSION ([0-9.]+)').Matches[0].Groups[1].Value
$stageName = (Select-String -Path CMakeLists.txt -Pattern '^set\(FLUIDHEAD_STAGE "(\w*)"').Matches[0].Groups[1].Value
$label = if ($stageName) { "$version-$stageName" } else { $version }
Write-Host "FluidHead $label"

# --- build and test
cmd /c scripts\build.cmd
if ($LASTEXITCODE) { throw 'build failed' }
$build = Join-Path $root 'build'
$env:PATH = "$QtRoot\bin;$env:PATH"
& build\fluidhead_tests.exe quick
if ($LASTEXITCODE) { throw 'tests failed' }

# --- stage
$stage = Join-Path $build 'package\FluidHead'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item (Join-Path $build 'FluidHead.exe') $stage
& "$QtRoot\bin\windeployqt.exe" --release --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime `
    --skip-plugin-types generic,networkinformation,tls `
    --exclude-plugins qpdf,qgif,qtga,qtiff,qwbmp,qwebp,qicns,qcertonlybackend,qopensslbackend `
    (Join-Path $stage 'FluidHead.exe') | Out-Null
if ($LASTEXITCODE) { throw 'windeployqt failed' }
# App-local VC++ runtime (no separate redistributable install needed).
$crt = Get-ChildItem 'C:\Program Files (x86)\Microsoft Visual Studio\2022\*\VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT' -Directory |
    Sort-Object FullName -Descending | Select-Object -First 1
if (-not $crt) { throw 'VC runtime redist folder not found' }
foreach ($dll in 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'vcruntime140.dll', 'vcruntime140_1.dll') {
    Copy-Item (Join-Path $crt.FullName $dll) $stage
}

# --- user manual (scripts\build-manual.ps1 makes the PDFs)
$man = New-Item -ItemType Directory -Force (Join-Path $stage 'manual')
foreach ($lang in 'en', 'ja') { Copy-Item "docs\manual\FluidHead-Manual-$lang.pdf" $man }

# --- licenses
$lic = Join-Path $stage 'licenses'
New-Item -ItemType Directory -Force $lic | Out-Null
Copy-Item LICENSE (Join-Path $lic 'FluidHead-LICENSE-GPL-3.0.txt')
Copy-Item THIRD-PARTY-NOTICES.md (Join-Path $lic 'THIRD-PARTY-NOTICES.md')
Copy-Item -Recurse licenses\qt (Join-Path $lic 'qt')
Copy-Item -Recurse licenses\python-elgato-streamdeck (Join-Path $lic 'python-elgato-streamdeck')
@"
FluidHead $label
Source: https://github.com/toshiyaaa/FluidHead/tree/v$label
Built:  $(Get-Date -Format 'yyyy-MM-dd HH:mm')
Qt:     $(Split-Path -Leaf (Split-Path -Parent $QtRoot))
"@ | Out-File -Encoding utf8 (Join-Path $lic 'BUILD-INFO.txt')

# --- sign (optional)
$thumb = $env:FLUIDHEAD_SIGN_THUMBPRINT
$signtool = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\bin\10.*\x64\signtool.exe' |
    Sort-Object FullName -Descending | Select-Object -First 1
$isccArgs = @("/DAppVersion=$version", "/DAppLabel=$label", "/DStageDir=$stage", "/DOutputDir=$(Join-Path $build 'installer')")
if ($thumb) {
    if (-not $signtool) { throw 'signtool.exe not found' }
    # Sign every unsigned exe/dll so Smart App Control and SmartScreen trust them.
    $unsigned = Get-ChildItem $stage -Recurse -Include *.exe, *.dll |
        Where-Object { (Get-AuthenticodeSignature $_.FullName).Status -ne 'Valid' }
    foreach ($f in $unsigned) {
        & $signtool.FullName sign /sha1 $thumb /fd sha256 /tr http://time.certum.pl /td sha256 /d FluidHead $f.FullName | Out-Null
        if ($LASTEXITCODE) { throw "signing failed: $($f.FullName)" }
    }
    Write-Host "signed $($unsigned.Count) file(s)"
    $isccArgs += '/DSign'
    $isccArgs += "/Sfluidheadsign=`$q$($signtool.FullName)`$q sign /sha1 $thumb /fd sha256 /tr http://time.certum.pl /td sha256 /d `$qFluidHead`$q `$f"
} else {
    Write-Warning 'FLUIDHEAD_SIGN_THUMBPRINT is not set: building an UNSIGNED installer'
}

# --- installer
$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'ISCC.exe (Inno Setup 6) not found' }
& $iscc /Q @isccArgs installer\FluidHead.iss
if ($LASTEXITCODE) { throw 'ISCC failed' }

$setup = Join-Path $build "installer\FluidHead-$label-Setup.exe"
if ($thumb) {
    & $signtool.FullName verify /pa $setup | Out-Null
    if ($LASTEXITCODE) { throw 'installer signature does not verify' }
}
$size = '{0:N1} MB' -f ((Get-Item $setup).Length / 1MB)
Write-Host "OK: $setup ($size)"
