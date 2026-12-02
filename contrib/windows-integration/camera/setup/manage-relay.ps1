[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Install','Verify','Remove')][string]$Action,
    [Parameter(Mandatory)][string]$ExpectedMacAddress,
    [string]$Folder = $PSScriptRoot,
    [string]$ConfigPath,
    [ValidatePattern('^[0-9a-fA-F]{64}$')][string]$RelaySha256 = '1DD9F8A24099DE959A38BA170FBB45C69DD43280D42E8F946A55E61D3107C3F2'
)
$ErrorActionPreference = 'Stop'
$name = 'TartCameraRelay'
$root = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) $name
$exe = Join-Path $root 'TartCameraRelay.exe'
$cfg = Join-Path $root 'camera.config'
$stamp = Join-Path $root '.tart-camera-relay'
$release = $RelaySha256.ToUpperInvariant()
$mac = ($ExpectedMacAddress -replace '[:-]','').ToUpperInvariant()
$admin = [System.Security.Principal.SecurityIdentifier]::new('S-1-5-32-544')
$system = [System.Security.Principal.SecurityIdentifier]::new('S-1-5-18')
$service = [System.Security.Principal.SecurityIdentifier]::new('S-1-5-19')
$marker = "Tart Camera Relay v1`n$mac`n"
$allowed = @($admin.Value,$system.Value,$service.Value)
$files = @($exe,$cfg,$stamp)
if ($mac -notmatch '^[A-F0-9]{12}$') { throw 'Invalid expected guest MAC.' }
if (-not @(Get-NetAdapter | Where-Object {($_.MacAddress -replace '[:-]','') -eq $mac}).Count) {
    throw 'This computer does not match the requested guest MAC.'
}
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole($admin)) { throw 'Run from an elevated Windows PowerShell session.' }

function Check-PathKind([string]$p,[bool]$directory) {
    $item = Get-Item -LiteralPath $p -Force
    if ([bool]$item.PSIsContainer -ne $directory -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Refusing unexpected file type at $p"
    }
}
function Check-Config([string]$p) {
    Check-PathKind $p $false
    if ((Get-Item -LiteralPath $p).Length -gt 512) { throw 'Invalid camera configuration size.' }
    $lines = [IO.File]::ReadAllLines($p)
    $address = $null
    if ($lines.Count -lt 3 -or $lines.Count -gt 4 -or
        -not [Net.IPAddress]::TryParse($lines[0],[ref]$address) -or
        $address.AddressFamily -ne 'InterNetwork' -or $address.ToString() -ne $lines[0] -or
        $lines[1] -notmatch '^[a-f0-9]{64}$' -or $lines[2] -cnotmatch '^[a-f0-9]{64}$') {
        throw 'Invalid camera pairing data.'
    }
    if ($lines.Count -eq 4 -and $lines[3] -and ($lines[3] -replace '[:-]','') -ne $mac) {
        throw 'The camera configuration belongs to a different guest.'
    }
}
function New-DirectoryAcl {
    $acl = [Security.AccessControl.DirectorySecurity]::new()
    $acl.SetAccessRuleProtection($true,$false)
    $acl.SetOwner($admin)
    foreach ($sid in @($admin,$system,$service)) {
        $rights = if ($sid.Value -eq $service.Value) { 'ReadAndExecute' } else { 'FullControl' }
        $rule = [Security.AccessControl.FileSystemAccessRule]::new($sid,$rights,'ContainerInherit,ObjectInherit','None','Allow')
        $acl.AddAccessRule($rule)
    }
    return $acl
}
function Check-Acl([string]$p) {
    $acl = Get-Acl -LiteralPath $p
    if ($acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin @($admin.Value,$system.Value)) {
        throw "Unexpected owner at $p"
    }
    $rules = @($acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier]))
    if ($rules.Count -ne 3) { throw "Unexpected access rules at $p" }
    foreach ($sid in $allowed) {
        $one = @($rules | Where-Object { $_.IdentityReference.Value -eq $sid -and $_.AccessControlType -eq 'Allow' })
        if ($one.Count -ne 1) { throw "Unexpected access rules at $p" }
        $rights = $one[0].FileSystemRights
        if ($sid -eq $service.Value) {
            $read = [Security.AccessControl.FileSystemRights]::ReadAndExecute
            $max = $read -bor [Security.AccessControl.FileSystemRights]::Synchronize
            if (($rights -band $read) -ne $read -or ($rights -band (-bnot [int]$max))) {
                throw 'The relay account must have read and execute access only.'
            }
        } elseif ($rights -ne [Security.AccessControl.FileSystemRights]::FullControl) {
            throw 'Administrators and SYSTEM require full control.'
        }
    }
    if ($p -eq $root -and -not $acl.AreAccessRulesProtected) { throw 'Relay directory inherited an ACL.' }
}
function Write-NewFile([string]$p,[byte[]]$bytes) {
    $tmp = Join-Path ([IO.Path]::GetDirectoryName($p)) ([Guid]::NewGuid().ToString('N') + '.tmp')
    try {
        $stream = [IO.FileStream]::new($tmp,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,
            [IO.FileShare]::None,4096,[IO.FileOptions]::WriteThrough)
        try { $stream.Write($bytes,0,$bytes.Length); $stream.Flush($true) } finally { $stream.Dispose() }
        $acl = Get-Acl -LiteralPath $tmp
        $acl.SetOwner($admin)
        Set-Acl -LiteralPath $tmp -AclObject $acl
        Check-Acl $tmp
        [IO.File]::Move($tmp,$p)
    } finally { if ([IO.File]::Exists($tmp)) { [IO.File]::Delete($tmp) } }
}
function Check-OwnedFiles {
    Check-PathKind $root $true
    Check-Acl $root
    foreach ($p in $files) { Check-PathKind $p $false; Check-Acl $p }
    if ([IO.File]::ReadAllText($stamp) -cne $marker) { throw 'Unexpected relay ownership marker.' }
    if ((Get-FileHash -LiteralPath $exe).Hash -ne $release) { throw 'Relay executable differs from the release.' }
    Check-Config $cfg
}
function Check-Task($task) {
    if (-not $task) { throw 'Relay scheduled task is missing.' }
    $id = $task.Principal.UserId
    if ($id -notlike 'S-1-*') {
        $id = ([Security.Principal.NTAccount]::new($id)).Translate([Security.Principal.SecurityIdentifier]).Value
    }
    if ($id -ne $service.Value -or $task.Principal.LogonType -ne 'ServiceAccount' -or
        $task.Actions.Count -ne 1 -or $task.Actions[0].Execute -ne $exe -or $task.Actions[0].Arguments -or
        $task.Triggers.Count -ne 1 -or $task.Triggers[0].CimClass.CimClassName -ne 'MSFT_TaskBootTrigger') {
        throw 'A task with this name has an unexpected identity, action, or trigger.'
    }
}
function Check-Listening {
    for ($i = 0; $i -lt 25; $i++) {
        $listeners = @(Get-NetTCPConnection -State Listen -LocalPort 47837 -ErrorAction SilentlyContinue)
        if ($listeners.Count) { break }
        Start-Sleep -Milliseconds 400
    }
    if ($listeners.Count -ne 1 -or $listeners[0].LocalAddress -ne '127.0.0.1') {
        throw 'Expected one loopback relay endpoint on port 47837.'
    }
    $process = Get-CimInstance Win32_Process -Filter ("ProcessId=" + $listeners[0].OwningProcess)
    if ($process.ExecutablePath -ne $exe -or (Invoke-CimMethod -InputObject $process -MethodName GetOwnerSid).Sid -ne $service.Value) {
        throw 'The listening process has an unexpected executable or identity.'
    }
}
function Find-RelayTask {
    return Get-ScheduledTask -TaskPath '\' -TaskName $name -ErrorAction SilentlyContinue
}

$task = Find-RelayTask
$exists = Test-Path -LiteralPath $root
if ($task) { Check-Task $task }
if ($exists) { Check-OwnedFiles }
if ($task -and -not $exists) { throw 'Task exists without its managed installation.' }

if ($Action -eq 'Remove') {
    if (-not $exists) { 'Relay is absent.'; return }
    $unknown = @(Get-ChildItem -LiteralPath $root -Force | Where-Object { $_.FullName -notin $files })
    if ($unknown.Count) { throw 'Refusing removal while unrelated files exist in the relay directory.' }
    if ($task) {
        Stop-ScheduledTask -InputObject $task
        Unregister-ScheduledTask -TaskPath '\' -TaskName $name -Confirm:$false
    }
    for ($i=0; $i -lt 25 -and @(Get-CimInstance Win32_Process -Filter "Name='TartCameraRelay.exe'" |
            Where-Object ExecutablePath -eq $exe).Count; $i++) { Start-Sleep -Milliseconds 200 }
    foreach ($p in $files) { [IO.File]::Delete($p) }
    [IO.Directory]::Delete($root,$false)
    'Removed camera relay and its private configuration.'
    return
}
if ($Action -eq 'Verify') {
    if (-not $exists) { throw 'Relay installation is missing.' }
    Check-Task $task
    Check-Listening
    'Verified relay release, restricted ACL, startup task, and Local Service loopback listener.'
    return
}

$stagedExe = Join-Path $Folder 'TartCameraRelay.exe'
if (-not $ConfigPath) { $ConfigPath = Join-Path $Folder 'camera.config' }
Check-PathKind $stagedExe $false
Check-Config $ConfigPath
if ((Get-FileHash -LiteralPath $stagedExe).Hash -ne $release) { throw 'Unexpected staged relay SHA-256.' }
if ($exists -and (Get-FileHash -LiteralPath $ConfigPath).Hash -ne (Get-FileHash -LiteralPath $cfg).Hash) {
    throw 'Existing relay uses another pairing. Remove it explicitly before re-pairing.'
}
$created = $false
$registered = $false
$pending = $null
try {
    if (-not $exists) {
        $pending = $root + '.' + [Guid]::NewGuid().ToString('N')
        [IO.Directory]::CreateDirectory($pending,(New-DirectoryAcl)) | Out-Null
        Check-Acl $pending
        Write-NewFile (Join-Path $pending '.tart-camera-relay') ([Text.Encoding]::ASCII.GetBytes($marker))
        Write-NewFile (Join-Path $pending 'TartCameraRelay.exe') ([IO.File]::ReadAllBytes($stagedExe))
        Write-NewFile (Join-Path $pending 'camera.config') ([IO.File]::ReadAllBytes($ConfigPath))
        [IO.Directory]::Move($pending,$root)
        $pending = $null
        $created = $true
        Check-OwnedFiles
    }
    if (-not $task) {
        $identity = New-ScheduledTaskPrincipal -UserId $service.Value -LogonType ServiceAccount -RunLevel Limited
        $options = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew -StartWhenAvailable -RestartCount 6 -RestartInterval (New-TimeSpan -Minutes 1) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
        $trigger = New-ScheduledTaskTrigger -AtStartup
        $run = New-ScheduledTaskAction -Execute $exe -WorkingDirectory $root
        Register-ScheduledTask -TaskName $name -TaskPath '\' -Principal $identity -Settings $options -Trigger $trigger -Action $run | Out-Null
        $registered = $true
        $task = Find-RelayTask
        Check-Task $task
    }
    if ($task.State -ne 'Running') { Start-ScheduledTask -InputObject $task }
    Check-Listening
    'Installed and verified camera relay on 127.0.0.1:47837.'
} catch {
    if ($pending -and [IO.Directory]::Exists($pending)) {
        foreach ($p in $files) {
            $partial = Join-Path $pending ([IO.Path]::GetFileName($p))
            if ([IO.File]::Exists($partial)) { [IO.File]::Delete($partial) }
        }
        [IO.Directory]::Delete($pending,$false)
    }
    if ($registered) {
        Stop-ScheduledTask -TaskPath '\' -TaskName $name -ErrorAction SilentlyContinue
        Unregister-ScheduledTask -TaskPath '\' -TaskName $name -Confirm:$false -ErrorAction SilentlyContinue
    }
    if ($created) {
        foreach ($p in $files) { if ([IO.File]::Exists($p)) { [IO.File]::Delete($p) } }
        [IO.Directory]::Delete($root,$false)
    }
    throw
}
