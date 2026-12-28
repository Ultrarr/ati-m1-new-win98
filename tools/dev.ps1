# PowerShell 7 on Windows. Run the same Makefile as CI, restoring the caller's environment.
# Example: ./tools/dev.ps1 check -Tools ../nfs2-86box/tools
param(
    [ValidateSet('help', 'doctor', 'check', 'driver', 'bench', 'runner', 'package', 'list')]
    [string]$Target = 'help',
    [string]$Tools = $env:M1_TOOLS,
    [string]$Python = $env:PYTHON
)
$ErrorActionPreference = 'Stop'
$saved = @{}
foreach ($key in 'PATH','WATCOM','INCLUDE','TMP','TEMP','PYTHON','PYTHONUTF8') {
    $saved[$key] = [Environment]::GetEnvironmentVariable($key)
}
# Open Watcom needs an ASCII path. Forward slashes survive the make shell.
$fs = New-Object -ComObject Scripting.FileSystemObject
if ($Tools) { $Tools = (Resolve-Path -LiteralPath $Tools).Path }
if (!$Python) {
    $bundled = Join-Path (Split-Path (Split-Path $PSHOME)) 'python/python.exe'
    if (Test-Path $bundled) { $Python = $bundled }
    else { $Python = 'python.exe' }
}
$Python = (Get-Command $Python -CommandType Application | Select-Object -First 1).Source

Push-Location "$PSScriptRoot/.."
try {
    if ($Tools) {
        $env:PATH = "$Tools\w64devkit\bin;$env:PATH"
        $env:WATCOM = "$Tools\ci\watcom"
    }
    if ($env:WATCOM -and (Test-Path -LiteralPath $env:WATCOM)) {
        $env:WATCOM = $fs.GetFolder($env:WATCOM).ShortPath.Replace('\','/')
        $env:PATH = "$env:WATCOM/binnt64;$env:WATCOM/binnt;$env:PATH"
        $env:INCLUDE = "$env:WATCOM/h/win;$env:WATCOM/h"
    }
    if ($Target -eq 'doctor') {
        & $Python ci/doctor.py
        if ($LASTEXITCODE) { throw 'Missing build prerequisites (see docs/CI.md).' }
        return
    }
    $env:PYTHONUTF8 = '1'
    $env:PYTHON = $Python.Replace('\','/')
    if (!(Get-Command make.exe -ErrorAction SilentlyContinue)) {
        throw 'GNU Make not found. Add w64devkit/bin to PATH or pass -Tools (see docs/CI.md).'
    }
    $tmpDir = New-Item -ItemType Directory -Force out/tmp
    $env:TMP = $env:TEMP = $fs.GetFolder($tmpDir.FullName).ShortPath
    & make.exe $Target
    if ($LASTEXITCODE) { throw "make $Target failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
    foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
}
