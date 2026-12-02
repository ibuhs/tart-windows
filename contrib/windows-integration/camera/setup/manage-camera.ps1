[CmdletBinding()]
param(
    [ValidateSet('Install','Register','Remove','List','Verify','Read','Uninstall')][string]$Action = 'List',
    [string]$ExpectedMacAddress = '',
    [string]$PayloadDirectory = (Join-Path $env:USERPROFILE 'TartCameraPayload'),
    [string]$SourceSha256 = '',
    [string]$ControlSha256 = ''
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

if ($ExpectedMacAddress -notmatch '^[0-9A-Fa-f]{2}([:-]?[0-9A-Fa-f]{2}){5}$') {
    throw 'ExpectedMacAddress is required.'
}
$mac = $ExpectedMacAddress -replace '[:-]', ''
$matchingAdapters = @(Get-NetAdapter | Where-Object { ($_.MacAddress -replace '[:-]', '') -eq $mac })
if ($matchingAdapters.Count -ne 1) { throw 'VM adapter did not match.' }
if ((Get-CimInstance Win32_Processor | Select-Object -First 1 -ExpandProperty Architecture) -ne 12 -or
    [int](Get-CimInstance Win32_OperatingSystem).BuildNumber -lt 22000) {
    throw 'This package requires Windows 11 ARM64, build 22000 or later.'
}
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = [Security.Principal.WindowsPrincipal]::new($identity)
if ($Action -in 'Install','Uninstall' -and
    -not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Install and Uninstall require elevated PowerShell.'
}
if ((Get-CimInstance Win32_ComputerSystem).UserName -ne $identity.Name) {
    throw 'The Windows console must be signed in to this same user.'
}

$installDir = Join-Path $env:ProgramFiles 'Tart Camera'
$sourcePath = Join-Path $installDir 'TartCameraSource.dll'
$controlPath = Join-Path $installDir 'TartCameraCtl.exe'
$classPath = 'SOFTWARE\Classes\CLSID\{BA16E73B-923C-4AA4-9A38-A1AD6FAF5716}'
$description = 'Tart Camera Media Source'

function Assert-RegularPath([string]$Path, [bool]$Directory) {
    $item = Get-Item -LiteralPath $Path
    if ($item.PSIsContainer -ne $Directory -or
        ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Unexpected local file or directory type.'
    }
}

function Assert-NativeBinary([string]$Path, [bool]$Dll) {
    Assert-RegularPath $Path $false
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        if ($reader.BaseStream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5A4D) {
            throw 'Expected a Windows PE image.'
        }
        $reader.BaseStream.Position = 0x3c
        $offset = $reader.ReadUInt32()
        if ($offset -gt $reader.BaseStream.Length - 24) { throw 'Invalid PE header.' }
        $reader.BaseStream.Position = $offset
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0xAA64) {
            throw 'Expected a native ARM64 Windows image.'
        }
        $reader.BaseStream.Position = $offset + 22
        $characteristics = $reader.ReadUInt16()
        if ([bool]($characteristics -band 0x2000) -ne $Dll) {
            throw 'Unexpected PE image type.'
        }
    } finally {
        $reader.Dispose()
    }
}

function Copy-VerifiedBinary([string]$Source, [string]$Target, [string]$Hash, [bool]$Dll) {
    Assert-NativeBinary $Source $Dll
    if ($Hash -notmatch '^[0-9A-Fa-f]{64}$' -or
        (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash -ne $Hash) {
        throw 'Camera payload checksum did not match.'
    }
    if (Test-Path -LiteralPath $Target) {
        Assert-NativeBinary $Target $Dll
        if ((Get-FileHash -LiteralPath $Target -Algorithm SHA256).Hash -ne $Hash) {
            throw 'A different camera build is installed. Uninstall it first.'
        }
        return
    }
    $temp = Join-Path $installDir ('payload-' + [guid]::NewGuid().ToString('N') + '.stage')
    try {
        [IO.File]::Copy($Source, $temp)
        if ((Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash -ne $Hash) {
            throw 'Staged camera payload checksum did not match.'
        }
        [IO.File]::Move($temp, $Target)
    } finally {
        if (Test-Path -LiteralPath $temp -PathType Leaf) { Remove-Item -LiteralPath $temp }
    }
}

function Assert-OwnComClass($Key) {
    if (-not $Key) { throw 'The Tart Camera COM class is not installed.' }
    if ($Key.GetValue('') -ne $description -or $Key.ValueCount -ne 1 -or
        $Key.SubKeyCount -ne 1 -or $Key.GetSubKeyNames()[0] -ne 'InprocServer32') {
        throw 'The fixed COM class contains unexpected settings.'
    }
    $inproc = $Key.OpenSubKey('InprocServer32')
    try {
        if (-not $inproc -or $inproc.GetValue('') -ne $sourcePath -or
            $inproc.GetValue('ThreadingModel') -ne 'Both' -or
            $inproc.ValueCount -ne 2 -or $inproc.SubKeyCount -ne 0) {
            throw 'The fixed COM class belongs to a different installation.'
        }
    } finally {
        if ($inproc) { $inproc.Dispose() }
    }
}

function Invoke-CameraTool([string]$Command) {
    Assert-RegularPath $installDir $true
    Assert-NativeBinary $controlPath $false
    $id = [Guid]::NewGuid().ToString('N')
    $taskName = "Tart Camera Diagnostic $id"
    $tempDir = Join-Path $env:LOCALAPPDATA "TartCamera-$id"
    $result = Join-Path $tempDir 'result.json'
    $registered = $false
    $utf8 = [Text.UTF8Encoding]::new($false)
    New-Item -ItemType Directory -Path $tempDir | Out-Null
    try {
        $worker = @'
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
$root='TASK_RESULT_DIRECTORY'
$exe='TART_CAMERA_CONTROL_EXE'
$command='TART_CAMERA_COMMAND'
$out=Join-Path $root 'tool.stdout'
$err=Join-Path $root 'tool.stderr'
$child=$null
try {
    $child=Start-Process -FilePath $exe -ArgumentList $command -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $out -RedirectStandardError $err
    if (-not $child.WaitForExit(55000)) {
        $child.Kill()
        [void]$child.WaitForExit(3000)
        $report=[pscustomobject]@{status='error';stage='MediaFoundationTimedOut'}
    } elseif ((Get-Item -LiteralPath $out).Length -gt 0 -and (Get-Item -LiteralPath $out).Length -le 8192) {
        $report=[IO.File]::ReadAllText($out) | ConvertFrom-Json
    } else {
        $report=[pscustomobject]@{status='error';stage='NoMediaFoundationResult';exitCode=$child.ExitCode}
    }
} catch {
    $caught=$_.Exception
    $report=[pscustomobject]@{status='error';stage='InteractiveLauncher';hresult=('0x{0:X8}' -f $caught.HResult)}
} finally {
    if ($child) { $child.Dispose() }
}
$partial=Join-Path $root 'result.tmp'
[IO.File]::WriteAllText($partial, ($report | ConvertTo-Json -Depth 5 -Compress), [Text.UTF8Encoding]::new($false))
[IO.File]::Move($partial, (Join-Path $root 'result.json'))
'@
        $worker = $worker.Replace('TASK_RESULT_DIRECTORY',$tempDir.Replace("'","''")).Replace(
            'TART_CAMERA_CONTROL_EXE',$controlPath.Replace("'","''")).Replace('TART_CAMERA_COMMAND',$Command)
        $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($worker))
        $powershell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
        $taskAction = New-ScheduledTaskAction -Execute $powershell -Argument (
            "-NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand $encoded")
        $taskPrincipal = New-ScheduledTaskPrincipal -UserId $identity.Name -LogonType Interactive -RunLevel Limited
        $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Seconds 80) `
            -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
        Register-ScheduledTask -TaskName $taskName -Action $taskAction -Principal $taskPrincipal -Settings $settings |
            Out-Null
        $registered = $true
        Start-ScheduledTask -TaskName $taskName
        $deadline = [DateTime]::UtcNow.AddSeconds(72)
        while (-not (Test-Path -LiteralPath $result -PathType Leaf) -and [DateTime]::UtcNow -lt $deadline) {
            Start-Sleep -Milliseconds 200
        }
        if (-not (Test-Path -LiteralPath $result -PathType Leaf)) {
            return [pscustomobject]@{status='error';stage='InteractiveCameraTaskTimedOut'}
        }
        [IO.File]::ReadAllText($result, $utf8) | ConvertFrom-Json
    } finally {
        if ($registered) {
            $task = Get-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue
            if ($task -and $task.State -eq 'Running') {
                Stop-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue
            }
            Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
        }
        foreach ($name in 'tool.stdout','tool.stderr','result.tmp','result.json') {
            $path = Join-Path $tempDir $name
            if (Test-Path -LiteralPath $path -PathType Leaf) {
                Remove-Item -LiteralPath $path -ErrorAction SilentlyContinue
            }
        }
        if (-not (Get-ChildItem -LiteralPath $tempDir -Force -ErrorAction SilentlyContinue)) {
            Remove-Item -LiteralPath $tempDir -ErrorAction SilentlyContinue
        }
    }
}

function Write-Report($Report, [string[]]$SuccessfulStatus) {
    $Report | ConvertTo-Json -Depth 5 -Compress
    if ($Report.status -notin $SuccessfulStatus) { throw 'The requested camera operation failed.' }
}

if ($Action -in 'List','Verify','Read') {
    $expected = switch ($Action) {
        'Verify' { 'verified' }
        'Read' { 'frames_read' }
        'List' { 'present'; 'not_present' }
    }
    Write-Report (Invoke-CameraTool $Action.ToLowerInvariant()) $expected
    return
}

$machine = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
    [Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
try {
    $class = $machine.OpenSubKey($classPath)
    $hasClass = $null -ne $class
    try {
        if ($hasClass) { Assert-OwnComClass $class }
    } finally {
        if ($hasClass) { $class.Dispose() }
    }

    if ($Action -eq 'Install') {
        Assert-RegularPath $PayloadDirectory $true
        $inputSource = Join-Path $PayloadDirectory 'TartCameraSource.dll'
        $inputControl = Join-Path $PayloadDirectory 'TartCameraCtl.exe'
        foreach ($payload in @(@($inputSource,$SourceSha256,$true), @($inputControl,$ControlSha256,$false))) {
            Assert-NativeBinary $payload[0] $payload[2]
            if ($payload[1] -notmatch '^[0-9A-Fa-f]{64}$' -or
                (Get-FileHash -LiteralPath $payload[0] -Algorithm SHA256).Hash -ne $payload[1]) {
                throw 'The camera package checksums did not match.'
            }
        }

        if (-not (Test-Path -LiteralPath $installDir)) { New-Item -ItemType Directory -Path $installDir | Out-Null }
        Assert-RegularPath $installDir $true
        Copy-VerifiedBinary $inputSource $sourcePath $SourceSha256 $true
        Copy-VerifiedBinary $inputControl $controlPath $ControlSha256 $false
        # Camera Frame Server runs as Local Service in Session 0.
        if (-not $hasClass) {
            $class = $machine.CreateSubKey($classPath)
            try {
                $class.SetValue('', $description, [Microsoft.Win32.RegistryValueKind]::String)
                $inproc = $class.CreateSubKey('InprocServer32')
                try {
                    $inproc.SetValue('', $sourcePath, [Microsoft.Win32.RegistryValueKind]::String)
                    $inproc.SetValue('ThreadingModel', 'Both', [Microsoft.Win32.RegistryValueKind]::String)
                } finally { $inproc.Dispose() }
            } finally { $class.Dispose() }
        }
        # Keep the matching COM registration and binaries if the OS denies camera access.
        # Retrying Register or removing the package then remains possible.
        Write-Report (Invoke-CameraTool 'register') @('registered')
        return
    }

    if ($Action -eq 'Register') {
        if (-not $hasClass) { throw 'Install the camera package first.' }
        Assert-NativeBinary $sourcePath $true
        Write-Report (Invoke-CameraTool 'register') @('registered')
        return
    }

    if (-not $hasClass) {
        '{"status":"not_installed"}'
        return
    }
    if (Test-Path -LiteralPath $controlPath -PathType Leaf) {
        $removed = Invoke-CameraTool 'remove'
        if ($removed.status -notin 'removed','already_removed') {
            Write-Report $removed @('removed','already_removed')
        }
        if ($Action -eq 'Remove') { Write-Report $removed @('removed','already_removed'); return }
    } else {
        throw 'The camera control is missing. Re-stage the original package to remove the virtual camera.'
    }
    $machine.DeleteSubKeyTree($classPath, $false)
    if (Test-Path -LiteralPath $installDir) {
        Assert-RegularPath $installDir $true
        foreach ($binary in @(@($sourcePath,$true),@($controlPath,$false))) {
            if (Test-Path -LiteralPath $binary[0]) {
                Assert-NativeBinary $binary[0] $binary[1]
                Remove-Item -LiteralPath $binary[0]
            }
        }
        if (-not (Get-ChildItem -LiteralPath $installDir -Force)) { Remove-Item -LiteralPath $installDir }
    }
    '{"status":"uninstalled"}'
} finally {
    $machine.Dispose()
}
