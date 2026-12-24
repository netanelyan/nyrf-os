<#
.SYNOPSIS
    Removes nyrf OS from this PC: its boot entry and its loader, and - only
    when asked - its two partitions.

.DESCRIPTION
    Run it from an Administrator PowerShell:

        powershell -ExecutionPolicy Bypass -File .\uninstall-windows.ps1 -WhatIf
        powershell -ExecutionPolicy Bypass -File .\uninstall-windows.ps1
        powershell -ExecutionPolicy Bypass -File .\uninstall-windows.ps1 -RemovePartitions -GiveBackTo C

    By default it removes the firmware boot entry "nyrf OS" and
    \EFI\nyrf on the EFI system partition, and nothing else: nyrf-system and
    nyrf-home stay, with your files in nyrf-home, and install-windows.ps1 or
    the Linux installer can be pointed at them again.

    -RemovePartitions also deletes the partitions labelled NYRF-SYSTEM and
    NYRF-HOME - after you type DELETE - and -GiveBackTo C then grows C:
    over the space, when that space lies right after it.

    What it removes is found by what the installer recorded in
    %ProgramData%\nyrf\install.json, and checked against what is there: a
    boot entry is removed only if its path is \EFI\nyrf\nyrfboot.efi, a
    partition only if it carries nyrf's label. -WhatIf shows every step and
    changes nothing.

.PARAMETER RemovePartitions
    Delete nyrf-system and nyrf-home too, and everything on them.

.PARAMETER GiveBackTo
    With -RemovePartitions: the drive letter of the partition to grow over
    the freed space.

.PARAMETER WhatIf
    Show every step; change nothing.

.PARAMETER Log
    Where the log goes. By default %TEMP%\nyrf-uninstall-<date>.log.
#>
[CmdletBinding()]
param(
    [switch]$RemovePartitions,
    [string]$GiveBackTo = '',
    [switch]$WhatIf,
    [string]$Log = ''
)

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'

if ($Log -eq '') {
    $Log = Join-Path $env:TEMP ('nyrf-uninstall-{0:yyyyMMdd-HHmmss}.log' -f (Get-Date))
}

function Say([string]$Text) {
    Write-Host $Text
    Add-Content -LiteralPath $Log -Value $Text -Encoding UTF8
}

function Stop-Uninstall([string]$Why) {
    Say "STOPPED: $Why"
    Say "Log: $Log"
    exit 1
}

function Step([string]$What, [scriptblock]$Do) {
    if ($WhatIf) {
        Say "  [would] $What"
        Say ('          ' + ($Do.ToString().Trim() -replace '\s+', ' '))
        return
    }
    Say "  $What"
    try { & $Do } catch { Stop-Uninstall ("'$What' failed: " + $_.Exception.Message) }
}

Say "nyrf OS uninstaller for Windows, $(Get-Date -Format 'yyyy-MM-dd HH:mm')"
Say "Log: $Log"
if ($WhatIf) { Say 'This is a dry run (-WhatIf): nothing will be changed.' }
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    if (-not $WhatIf) { Stop-Uninstall 'run this from an Administrator PowerShell.' }
    Say 'Not elevated: a dry run can show only part of what is there.'
}

$state = $null
$statePath = Join-Path $env:ProgramData 'nyrf\install.json'
if (Test-Path -LiteralPath $statePath) {
    $state = Get-Content -Raw -LiteralPath $statePath | ConvertFrom-Json
    Say "Installed: nyrf $($state.version) on $($state.date), disk $($state.disk)"
}

# -- the boot entries whose path is nyrf's loader ---------------------------------------------

$entries = @()
$enum = $null
try { $enum = & bcdedit /enum firmware 2>$null } catch { $enum = $null }
if ($enum) {
    $id = $null
    foreach ($line in $enum) {
        if ($line -match '^\S+\s+(\{[0-9a-fA-F-]{36}\})\s*$') { $id = $Matches[1] }
        if ($id -and $line -match '\\EFI\\nyrf\\nyrfboot\.efi') { $entries += $id; $id = $null }
    }
} elseif ($state -and $state.bootEntry) {
    Say "The boot entries could not be listed; the one recorded is $($state.bootEntry)"
}
$entries = @($entries | Select-Object -Unique)
if ($entries.Count -eq 0) { Say 'No firmware boot entry points at \EFI\nyrf\nyrfboot.efi.' }

# -- the partitions --------------------------------------------------------------------------------

$nyrfParts = @()
foreach ($p in Get-Partition -ErrorAction SilentlyContinue) {
    $label = ''
    try { $label = ($p | Get-Volume -ErrorAction Stop).FileSystemLabel } catch { $label = '' }
    if ($label -eq 'NYRF-SYSTEM' -or $label -eq 'NYRF-HOME') { $nyrfParts += $p }
}
foreach ($p in $nyrfParts) {
    Say ("Partition {0} of disk {1}: {2:N1} GB, {3}" -f $p.PartitionNumber, $p.DiskNumber, ($p.Size / 1GB),
        ($p | Get-Volume).FileSystemLabel)
}

Say ''
Say 'The plan:'
foreach ($e in $entries) { Say "  remove the firmware boot entry $e" }
Say '  remove \EFI\nyrf from the EFI system partition'
if ($RemovePartitions) {
    foreach ($p in $nyrfParts) { Say "  delete partition $($p.PartitionNumber) of disk $($p.DiskNumber), and all on it" }
    if ($GiveBackTo -and $nyrfParts.Count -gt 0) { Say "  grow $($GiveBackTo): over the space freed, if it lies right after it" }
} else {
    Say '  keep nyrf-system and nyrf-home (-RemovePartitions deletes them)'
}
if (-not $WhatIf) {
    $a = Read-Host 'Type YES to go on'
    if ($a -cne 'YES') { Stop-Uninstall 'you did not type YES.' }
    if ($RemovePartitions -and $nyrfParts.Count -gt 0) {
        $a = Read-Host 'Everything in nyrf-home will be gone. Type DELETE to delete the partitions'
        if ($a -cne 'DELETE') { Stop-Uninstall 'you did not type DELETE.' }
    }
}

foreach ($e in $entries) {
    Step "remove the boot entry $e" {
        & bcdedit /delete $e | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'bcdedit /delete failed' }
    }
}
$used = @(Get-PSDrive -PSProvider FileSystem | ForEach-Object { $_.Name.ToUpperInvariant() })
$letter = @('S', 'R', 'Q', 'P', 'O', 'N', 'M') | Where-Object { $used -notcontains $_ } | Select-Object -First 1
Step "remove \EFI\nyrf from the EFI system partition, mounted on $($letter):" {
    & mountvol "$($letter):" /S
    if ($LASTEXITCODE -ne 0) { throw 'mountvol /S failed' }
    try {
        if (Test-Path -LiteralPath "$($letter):\EFI\nyrf") {
            Remove-Item -LiteralPath "$($letter):\EFI\nyrf" -Recurse -Force
        }
    } finally {
        & mountvol "$($letter):" /D
    }
}
if ($RemovePartitions) {
    foreach ($p in $nyrfParts) {
        Step "delete partition $($p.PartitionNumber) of disk $($p.DiskNumber)" {
            Remove-Partition -DiskNumber $p.DiskNumber -PartitionNumber $p.PartitionNumber -Confirm:$false
        }
    }
    if ($GiveBackTo -and $nyrfParts.Count -gt 0) {
        Step "grow $($GiveBackTo): over the free space after it" {
            $max = (Get-PartitionSupportedSize -DriveLetter $GiveBackTo).SizeMax
            Resize-Partition -DriveLetter $GiveBackTo -Size $max
        }
    }
}
Say ''
if ($WhatIf) { Say 'Dry run finished: nothing was changed.' } else { Say 'nyrf is removed from the boot.' }
Say "Log: $Log"
