param([string]$Output = (Join-Path $PSScriptRoot 'TartCameraRelay.exe'))
$ErrorActionPreference = 'Stop'
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) {
    $compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
}
& $compiler /nologo /target:winexe /platform:anycpu /optimize+ "/out:$Output" (Join-Path $PSScriptRoot 'TartCameraRelay.cs')
if ($LASTEXITCODE -ne 0) { throw "Relay build failed ($LASTEXITCODE)" }
