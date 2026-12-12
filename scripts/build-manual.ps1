# Prints docs\manual\manual_<lang>.html to FluidHead-Manual-<lang>.pdf with Microsoft Edge.
# Run it after changing the manual and commit the PDFs; package.ps1 puts them into the installer.
$ErrorActionPreference = 'Stop'
$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
$dir = Join-Path (Split-Path -Parent $PSScriptRoot) 'docs\manual'
$profileDir = Join-Path ([IO.Path]::GetTempPath()) ('fluidhead-manual-' + [Guid]::NewGuid().ToString('N'))
try {
    foreach ($lang in 'en', 'ja') {
        $html = Join-Path $dir "manual_$lang.html"
        $pdf = Join-Path $dir "FluidHead-Manual-$lang.pdf"
        if (Test-Path $pdf) { Remove-Item $pdf }
        & $edge --headless=new --disable-gpu --no-first-run --no-pdf-header-footer `
            "--user-data-dir=$profileDir" "--print-to-pdf=$pdf" ([Uri]$html).AbsoluteUri | Out-Null
        for ($i = 0; $i -lt 60 -and -not (Test-Path $pdf); $i++) { Start-Sleep -Milliseconds 500 }
        if (-not (Test-Path $pdf)) { throw "Edge did not write $pdf" }
        Write-Output "$pdf ($((Get-Item $pdf).Length) bytes)"
    }
} finally {
    Remove-Item $profileDir -Recurse -Force -ErrorAction SilentlyContinue
}
