[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Install', 'Rollback', 'Verify')][string]$Action,
    [Parameter(Mandatory)][ValidatePattern('^(?:[0-9A-Fa-f]{2}[:-]?){5}[0-9A-Fa-f]{2}$')][string]$ExpectedMacAddress,
    [string]$Payload
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$vendorAgentHash = 'cc5167af34bf5d6dc594e85d0c309af64c1e22b9f1297a5ef69ca99a403c479a'
$vendorServiceHash = '4862a0ecd865c3f9ede015df4639ab97a4a166a0580e0644ab2f42052b629060'
$patchedAgentHash = 'e48bc73528baf37bdd60cca7cc8472da924568f5c22ac2c52e19469b185de8d7'

$mac = $ExpectedMacAddress -replace '[:-]', ''
$vmMatch = @(Get-NetAdapter | Where-Object { ($_.MacAddress -replace '[:-]', '') -eq $mac })
if ($vmMatch.Count -ne 1) { throw 'The specified VM network adapter was not found.' }
if ((Get-CimInstance Win32_Processor | Select-Object -First 1 -ExpandProperty Architecture) -ne 12) {
    throw 'The SPICE clipboard package requires Windows ARM64.'
}

$directory = Join-Path $env:ProgramFiles 'Tart SPICE Clipboard'
$servicePath = Join-Path $directory 'vdservice.exe'
$agentPath = Join-Path $directory 'vdagent.exe'
$backupPath = Join-Path $directory 'vdagent.vendor.exe'
$service = Get-CimInstance Win32_Service -Filter "Name='vdservice'"
if (-not $service -or $service.PathName -ne ('"' + $servicePath + '"') -or $service.StartMode -ne 'Auto') {
    throw 'Expected the Tart SPICE service and its existing Automatic startup mode.'
}
if ((Get-Item -LiteralPath $directory).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'The clipboard install directory must be local.'
}

function Get-CheckedHash([string]$Path) {
    $file = Get-Item -LiteralPath $Path
    if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Unexpected target type for $Path."
    }
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Copy-VerifiedAgent([string]$Source, [string]$Hash, [string]$Destination, [bool]$Replace) {
    if ((Get-CheckedHash $Source) -ne $Hash) { throw 'Agent input checksum differs.' }
    $staging = Join-Path $directory ('vdagent.' + [guid]::NewGuid().ToString('N') + '.stage')
    $displaced = $staging + ".previous"
    try {
        [IO.File]::Copy($Source, $staging)
        if ((Get-CheckedHash $staging) -ne $Hash) { throw 'Staged agent checksum differs.' }
        if ($Replace) { [IO.File]::Replace($staging, $Destination, $displaced) }
        else { [IO.File]::Move($staging, $Destination) }
    } finally {
        foreach ($tempFile in $staging, $displaced) {
            if (Test-Path -LiteralPath $tempFile) { Remove-Item -LiteralPath $tempFile }
        }
    }
}

function Stop-ClipboardService {
    if ((Get-Service vdservice).Status -ne 'Stopped') { Stop-Service vdservice }
    (Get-Service vdservice).WaitForStatus('Stopped', [TimeSpan]::FromSeconds(15))
    if (Get-Process vdagent -ErrorAction SilentlyContinue) {
        throw 'A Windows SPICE agent still has the binary open.'
    }
}

function Start-PatchedService {
    if ((Get-Service vdservice).Status -ne 'Running') { Start-Service vdservice }
    (Get-Service vdservice).WaitForStatus('Running', [TimeSpan]::FromSeconds(15))
    $consoleActive = [bool](Get-CimInstance Win32_ComputerSystem).UserName
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    do {
        $agent = Get-Process vdagent -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -eq $agentPath -and $_.SessionId -gt 0 } |
            Select-Object -First 1
        if ($agent -or -not $consoleActive) { break }
        Start-Sleep -Milliseconds 250
    } while ([DateTime]::UtcNow -lt $deadline)
    Start-Sleep -Seconds 4
    if ((Get-Service vdservice).Status -ne 'Running' -or ($consoleActive -and
        (-not $agent -or -not (Get-Process -Id $agent.Id -ErrorAction SilentlyContinue)))) {
        throw 'The patched service did not stay up.'
    }
}

if ((Get-CheckedHash $servicePath) -ne $vendorServiceHash) { throw 'Unexpected clipboard service binary.' }
$currentHash = Get-CheckedHash $agentPath
if ($currentHash -notin @($vendorAgentHash, $patchedAgentHash)) { throw 'Unexpected installed clipboard agent.' }
if ((Test-Path -LiteralPath $backupPath) -and (Get-CheckedHash $backupPath) -ne $vendorAgentHash) {
    throw 'The backup clipboard agent checksum differs.'
}
if ($Action -eq 'Verify') {
    [pscustomobject]@{
        Patched = $currentHash -eq $patchedAgentHash
        BackupPresent = Test-Path -LiteralPath $backupPath
        ServiceStatus = (Get-Service vdservice).Status.ToString()
        InteractiveAgent = [bool](Get-Process vdagent -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -eq $agentPath -and $_.SessionId -gt 0 })
    }
    return
}

if ($Action -eq 'Rollback') {
    if ($currentHash -eq $vendorAgentHash) { 'Vendor agent already installed.'; return }
    if ((Get-CheckedHash $backupPath) -ne $vendorAgentHash) { throw 'Expected a verified vendor backup.' }
    Stop-ClipboardService
    Copy-VerifiedAgent $backupPath $vendorAgentHash $agentPath $true
    'Vendor agent restored. The service will start at next boot.'
    return
}

if ($currentHash -eq $patchedAgentHash) {
    if ((Get-CheckedHash $backupPath) -ne $vendorAgentHash) { throw 'Expected a verified vendor backup.' }
    Start-PatchedService
    'Patched clipboard agent already running.'
    return
}

if (-not $Payload) { $Payload = Join-Path $PSScriptRoot 'vdagent.exe' }
if ((Get-CheckedHash $Payload) -ne $patchedAgentHash) { throw 'Unexpected patched clipboard agent.' }
if (-not (Test-Path -LiteralPath $backupPath)) {
    Copy-VerifiedAgent $agentPath $vendorAgentHash $backupPath $false
}
$wasRunning = (Get-Service vdservice).Status -eq 'Running'
Stop-ClipboardService
try {
    Copy-VerifiedAgent $Payload $patchedAgentHash $agentPath $true
    Start-PatchedService
} catch {
    Stop-ClipboardService
    if ((Get-CheckedHash $agentPath) -eq $patchedAgentHash) {
        Copy-VerifiedAgent $backupPath $vendorAgentHash $agentPath $true
    }
    if ($wasRunning) { Start-Service vdservice }
    throw
}

'Patched clipboard agent installed and running.'
