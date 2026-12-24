<#
.SYNOPSIS
    Installs nyrf OS beside Windows (and Linux) on this PC's own disk.

.DESCRIPTION
    Run it from an Administrator PowerShell, from the folder of a release
    (kernel.elf, initrd.tar, nyrfboot.efi, manifest.txt beside this script):

        powershell -ExecutionPolicy Bypass -File .\install-windows.ps1 -WhatIf
        powershell -ExecutionPolicy Bypass -File .\install-windows.ps1

    What it does, in order, and only after you have read the plan and typed
    YES:

      1. takes SizeGB (16 by default) from the end of a partition - C: unless
         you say otherwise - with Resize-Partition, which is Windows' own
         shrink and moves no data it cannot move;
      2. makes two FAT32 partitions of type Microsoft basic data in that
         space: nyrf-system (1 GB, label NYRF-SYSTEM, no drive letter, so
         Windows leaves it alone) and nyrf-home (the rest, label NYRF-HOME,
         at most 32 GB, which is where Windows' FAT32 formatter stops);
      3. copies the system into nyrf-system as slot a, each file checked
         against the release's SHA-256;
      4. copies the loader to \EFI\nyrf\nyrfboot.efi on the EFI system
         partition - the one file nyrf ever puts there - and checks it;
      5. adds a firmware boot entry "nyrf OS" for it, as rEFInd does:
         bcdedit /copy {bootmgr}, then /set path, then {fwbootmgr}
         displayorder - last in the order, unless -First;
      6. offers to turn off Fast Startup, because a Windows that hibernated
         and a FAT volume another system changed do not mix.

    It stops, before changing anything, if: it is not elevated; the machine
    is not booted in UEFI mode or the disk is not GPT; Secure Boot is on (the
    firmware would refuse the unsigned loader); BitLocker protects a volume
    on the disk (changing the boot setup would ask for the recovery key);
    the disk has 4096-byte sectors or sits behind Intel RST/VMD (nyrf's
    drivers would not see it); nyrf is installed already; or the partition
    to shrink cannot give up the space and keep MinFreeGB free.

    -WhatIf prints every step and every command, and changes nothing; the
    checks still run, and need Administrator to see everything. Everything
    is logged; the log's path is printed at the start and at the end.
    uninstall-windows.ps1 undoes it.

.PARAMETER Source
    The folder with kernel.elf, initrd.tar, nyrfboot.efi and manifest.txt.
    By default, the folder this script is in.

.PARAMETER SizeGB
    How much space nyrf gets, in GB: 1 for the system, the rest for the
    home. 2 to 33; 16 by default.

.PARAMETER From
    The drive letter of the partition the space is taken from. C by default.

.PARAMETER MinFreeGB
    How much free space the shrunk partition must keep. 10 by default.

.PARAMETER First
    Put nyrf first in the firmware's boot order. Its menu then offers
    Windows and Linux. Without it, nyrf goes last, and you start it from the
    firmware's boot menu (F9 on an HP).

.PARAMETER WhatIf
    Show the plan and every command; change nothing.

.PARAMETER Yes
    Do not ask; for scripted testing only, and refused without -WhatIf.

.PARAMETER Log
    Where the log goes. By default %TEMP%\nyrf-install-<date>.log.
#>
[CmdletBinding()]
param(
    [string]$Source = $PSScriptRoot,
    [ValidateRange(2, 33)][int]$SizeGB = 16,
    [ValidatePattern('^[A-Za-z]$')][string]$From = 'C',
    [int]$MinFreeGB = 10,
    [switch]$First,
    [switch]$WhatIf,
    [switch]$Yes,
    [string]$Log = ''
)

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'

$BasicData = '{ebd0a0a2-b9e5-4433-87c0-68b6b72699c7}'
$EspType   = '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}'
$SystemGB  = 1
$GB        = [int64]1073741824
$MB        = [int64]1048576

if ($Log -eq '') {
    $Log = Join-Path $env:TEMP ('nyrf-install-{0:yyyyMMdd-HHmmss}.log' -f (Get-Date))
}

function Say([string]$Text) {
    Write-Host $Text
    Add-Content -LiteralPath $Log -Value $Text -Encoding UTF8
}

function Stop-Install([string]$Why) {
    Say ''
    Say "STOPPED: $Why"
    Say 'Nothing was changed by this run after the point above.'
    Say "Log: $Log"
    exit 1
}

# A step that changes something: run, or only shown under -WhatIf.
function Step([string]$What, [scriptblock]$Do) {
    if ($WhatIf) {
        Say "  [would] $What"
        Say ('          ' + ($Do.ToString().Trim() -replace '\s+', ' '))
        return $null
    }
    Say "  $What"
    try {
        return & $Do
    } catch {
        Stop-Install ("'$What' failed: " + $_.Exception.Message +
            "`n  What was done before it is in the log. uninstall-windows.ps1 removes it.")
    }
}

function Ask([string]$Question, [string]$Default) {
    if ($Yes) { return $Default }
    $a = Read-Host $Question
    if ($a -eq '') { return $Default }
    return $a
}

function Hash([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Free-Letter {
    $used = @(Get-PSDrive -PSProvider FileSystem | ForEach-Object { $_.Name.ToUpperInvariant() })
    foreach ($l in 'SRQPONMLKJIHGT'.ToCharArray()) {
        if ($used -notcontains [string]$l) { return [string]$l }
    }
    Stop-Install 'no free drive letter to mount the EFI system partition on'
}

# The boot.cfg a new install starts with: slot a, the menu for 3 seconds,
# padded to 512 bytes so that nyrf and its loader always rewrite it in place.
function New-BootCfg {
    $t = "# nyrf OS: which copy of the system boots. Read and written by the loader`n" +
         "# (\EFI\nyrf\nyrfboot.efi) and by nyrf's update; see INSTALL.md.`n" +
         "default=a`ntry=-`ntries=0`nfailed=-`ntimeout=3`nentry=nyrf`n"
    return $t + (' ' * (511 - $t.Length)) + "`n"
}

if ($Yes -and -not $WhatIf) {
    Write-Host '-Yes is for testing the plan with -WhatIf; an install always asks.'
    exit 2
}

Say "nyrf OS installer for Windows, $(Get-Date -Format 'yyyy-MM-dd HH:mm')"
Say "Log: $Log"
if ($WhatIf) { Say 'This is a dry run (-WhatIf): nothing will be changed.' }
Say ''

# -- 1. checks, which change nothing ---------------------------------------------------------

Say 'Checking:'
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    if (-not $WhatIf) { Stop-Install 'run this from an Administrator PowerShell (right-click, Run as administrator).' }
    Say '  not elevated: a dry run can show only part of the checks'
}

# The release: every file, its size and SHA-256 as the manifest gives them.
$manifestPath = Join-Path $Source 'manifest.txt'
if (-not (Test-Path -LiteralPath $manifestPath)) { Stop-Install "no manifest.txt in $Source" }
$manifest = Get-Content -LiteralPath $manifestPath
$version = ($manifest | Where-Object { $_ -match '^version (\S+)' } | ForEach-Object { $Matches[1] } |
    Select-Object -First 1)
if (-not $version) { Stop-Install "$manifestPath is not a nyrf manifest" }
foreach ($name in 'kernel.elf', 'initrd.tar', 'nyrfboot.efi') {
    $line = $manifest | Where-Object { $_ -match ('^file ' + [regex]::Escape($name) + ' (\d+) ([0-9a-f]{64})$') } |
        Select-Object -First 1
    if (-not $line) { Stop-Install "the manifest does not name $name" }
    $null = $line -match '^file \S+ (\d+) ([0-9a-f]{64})$'
    $size = [int64]$Matches[1]; $sha = $Matches[2]
    $path = Join-Path $Source $name
    if (-not (Test-Path -LiteralPath $path)) { Stop-Install "$name is missing from $Source" }
    if ((Get-Item -LiteralPath $path).Length -ne $size -or (Hash $path) -ne $sha) {
        Stop-Install "$name is not the file the manifest names: download the release again"
    }
}
Say "  release: nyrf $version, every file matches its manifest"

if ($env:firmware_type -ne 'UEFI') {
    Stop-Install "Windows was not started in UEFI mode (firmware_type is '$env:firmware_type'): nyrf boots only from UEFI."
}
Say '  firmware: UEFI'

$secure = $null
try { $secure = Confirm-SecureBootUEFI } catch { $secure = $null }
if ($secure -eq $true) {
    Stop-Install ("Secure Boot is on, and the firmware will not start nyrf's loader, which is not signed.`n" +
        "  Turn it off in the firmware settings (HP: Esc or F10 at power-on, then Advanced >`n" +
        "  Secure Boot Configuration), then run this again. If BitLocker is on, suspend it first:`n" +
        "  Suspend-BitLocker -MountPoint C: -RebootCount 1 - or turning Secure Boot off asks for the recovery key.")
} elseif ($secure -eq $false) {
    Say '  Secure Boot: off'
} else {
    Say '  Secure Boot: could not be read (needs Administrator); the install will check it'
    if (-not $WhatIf) { Stop-Install 'Secure Boot state could not be read.' }
}

$target = Get-Partition -DriveLetter $From -ErrorAction SilentlyContinue
if (-not $target) { Stop-Install "there is no partition with the drive letter $($From):" }
$disk = Get-Disk -Number $target.DiskNumber
Say ("  disk {0}: {1}, {2:N0} GB, {3}, {4}-byte sectors, bus {5}" -f $disk.Number, $disk.FriendlyName,
    ($disk.Size / $GB), $disk.PartitionStyle, $disk.LogicalSectorSize, $disk.BusType)
if ($disk.PartitionStyle -ne 'GPT') { Stop-Install "disk $($disk.Number) is $($disk.PartitionStyle), not GPT." }
if ($disk.LogicalSectorSize -ne 512) {
    Stop-Install "disk $($disk.Number) has $($disk.LogicalSectorSize)-byte sectors; nyrf's drivers read 512-byte ones."
}
if ($disk.BusType -eq 'RAID') {
    Stop-Install ("disk $($disk.Number) is behind Intel RST/VMD (bus type RAID), which nyrf cannot see past.`n" +
        "  It would need the firmware's storage mode changed to AHCI, which Windows has to be prepared for first.")
}

# BitLocker, on any volume: what a protected one is, by the BitLocker module
# where Windows has it, else by WMI's Win32_EncryptableVolume, which Home
# editions with Device Encryption have too. Both answer in numbers and names,
# not in the words of manage-bde, which differ with Windows' language. Either
# needs Administrator; a state that cannot be read stops the install.
$locked = $null
try {
    $locked = @(Get-BitLockerVolume -ErrorAction Stop | Where-Object { [string]$_.ProtectionStatus -eq 'On' } |
        ForEach-Object { $_.MountPoint })
} catch {
    try {
        $locked = @(Get-CimInstance -Namespace 'root\cimv2\Security\MicrosoftVolumeEncryption' `
            -ClassName Win32_EncryptableVolume -ErrorAction Stop | Where-Object { $_.ProtectionStatus -ne 0 } |
            ForEach-Object { $_.DriveLetter })
    } catch { $locked = $null }
}
if ($null -eq $locked) {
    Say '  BitLocker: could not be read (needs Administrator); the install will check it'
    if (-not $WhatIf) { Stop-Install 'the BitLocker state could not be read.' }
} elseif ($locked.Count -gt 0) {
    Stop-Install ("BitLocker protects $($locked -join ', '). Adding a boot entry and changing Secure Boot would`n" +
        "  ask for the recovery key at the next boot. Save the key (https://aka.ms/myrecoverykey),`n" +
        "  then either turn BitLocker off (manage-bde -off C:, and wait for it to finish) or, if you`n" +
        "  know what that means, suspend it until the setup is done. Then run this again.")
} else {
    Say '  BitLocker: protection is off on every volume'
}

$parts = @(Get-Partition -DiskNumber $disk.Number | Sort-Object Offset)
$esp = $parts | Where-Object { $_.GptType -eq $EspType } | Select-Object -First 1
if (-not $esp) { Stop-Install "disk $($disk.Number) has no EFI system partition." }
foreach ($p in $parts) {
    $label = ''
    try { $label = ($p | Get-Volume -ErrorAction Stop).FileSystemLabel } catch { $label = '' }
    if ($label -eq 'NYRF-SYSTEM' -or $label -eq 'NYRF-HOME') {
        Stop-Install ("nyrf is installed already (partition $($p.PartitionNumber) is $label). Update it from nyrf`n" +
            "  with the update command, or remove it with uninstall-windows.ps1 first.")
    }
}

Say ''
Say "Disk $($disk.Number) as it is now:"
foreach ($p in $parts) {
    $label = ''
    try { $label = ($p | Get-Volume -ErrorAction Stop).FileSystemLabel } catch { $label = '' }
    $letter = ''
    if ($p.DriveLetter -and [string]$p.DriveLetter -ne "`0") { $letter = "$($p.DriveLetter):" }
    Say ("  {0,2}  {1,10:N1} GB at {2,8:N0} MB  {3,-22} {4,-3} {5}" -f $p.PartitionNumber, ($p.Size / $GB),
        ($p.Offset / $MB), $p.Type, $letter, $label)
}

# -- 2. the plan --------------------------------------------------------------------------------

$homeGB = $SizeGB - $SystemGB
$take = [int64]$SizeGB * $GB
$supported = $null
try {
    $supported = Get-PartitionSupportedSize -DiskNumber $disk.Number -PartitionNumber $target.PartitionNumber
} catch {
    if (-not $WhatIf) { Stop-Install ("Windows would not say how far $($From): can shrink: " + $_.Exception.Message) }
    Say "  how far $($From): can shrink: could not be read (needs Administrator); the install will check it"
}
$newSize = [int64]($target.Size - $take)
$newSize = $newSize - ($newSize % $MB)
$volume = $target | Get-Volume
$freeAfter = $volume.SizeRemaining - ($target.Size - $newSize)
if ($supported -and $newSize -lt $supported.SizeMin) {
    $msg = "$($From): can shrink to {0:N1} GB at the least; taking $SizeGB GB would leave it {1:N1} GB." -f `
        ($supported.SizeMin / $GB), ($newSize / $GB)
    Stop-Install ($msg + "`n  Free some space, run Disk Cleanup, or ask for less with -SizeGB.")
}
if ($freeAfter -lt [int64]$MinFreeGB * $GB) {
    $msg = "$($From): would keep only {0:N1} GB free, less than $MinFreeGB GB." -f ($freeAfter / $GB)
    Stop-Install ($msg + ' Ask for less with -SizeGB.')
}
# The space freed starts where the shrunk partition will end; nyrf's two go
# there, one after the other, and must not reach the next partition.
$start = [int64]($target.Offset + $newSize)
$start = $start + (($MB - ($start % $MB)) % $MB)
$sysOffset = $start
$homeOffset = $sysOffset + [int64]$SystemGB * $GB
$end = $homeOffset + [int64]$homeGB * $GB
$next = $parts | Where-Object { $_.Offset -gt $target.Offset } | Select-Object -First 1
if ($next -and $end -gt $next.Offset) {
    Stop-Install 'the space taken would not fit before the next partition; nothing to do safely.'
}
$homeUnit = 4096
if ($homeGB -gt 8) { $homeUnit = 8192 }
if ($homeGB -gt 16) { $homeUnit = 16384 }

$espLetter = Free-Letter
Say ''
Say 'The plan:'
Say ("  shrink $($From): from {0:N1} GB to {1:N1} GB; it keeps {2:N1} GB free" -f ($target.Size / $GB),
    ($newSize / $GB), ($freeAfter / $GB))
Say ("  nyrf-system: $SystemGB GB FAT32 at {0:N0} MB, label NYRF-SYSTEM, no drive letter" -f ($sysOffset / $MB))
Say ("  nyrf-home:   $homeGB GB FAT32 at {0:N0} MB, label NYRF-HOME, {1} KB clusters" -f ($homeOffset / $MB),
    ($homeUnit / 1024))
Say "  nyrf $version into nyrf-system as slot a"
Say "  the loader to \EFI\nyrf\nyrfboot.efi on the EFI system partition (partition $($esp.PartitionNumber))"
if ($First) { $order = '/addfirst' } else { $order = '/addlast' }
Say "  a firmware boot entry 'nyrf OS', $($order.Substring(4)) in the boot order"
Say ''
if ($WhatIf) {
    Say 'The steps, as they would run:'
} else {
    Say 'Back up what matters to you before going on. Shrinking a partition is safe when Windows says it'
    Say 'can, but this is your only disk.'
    $answer = Ask "Type YES to install nyrf on disk $($disk.Number), taking $SizeGB GB from $($From):" ''
    if ($answer -cne 'YES') { Stop-Install 'you did not type YES.' }
}

# -- 3. the install ------------------------------------------------------------------------------

$stateDir = Join-Path $env:ProgramData 'nyrf'
Step "a copy of the boot configuration, to $stateDir" {
    New-Item -ItemType Directory -Force -Path $stateDir | Out-Null
    & bcdedit /export (Join-Path $stateDir ('bcd-before-nyrf-{0:yyyyMMdd-HHmmss}' -f (Get-Date))) | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'bcdedit /export failed' }
}
Step "shrink $($From): to $newSize bytes" {
    Resize-Partition -DiskNumber $disk.Number -PartitionNumber $target.PartitionNumber -Size $newSize
}
$sys = Step 'make nyrf-system' {
    New-Partition -DiskNumber $disk.Number -Offset $sysOffset -Size ([int64]$SystemGB * $GB) -GptType $BasicData
}
Step 'format nyrf-system FAT32, label NYRF-SYSTEM' {
    Format-Volume -Partition $sys -FileSystem FAT32 -NewFileSystemLabel 'NYRF-SYSTEM' -AllocationUnitSize 4096 `
        -Confirm:$false -Force | Out-Null
}
$homePart = Step 'make nyrf-home' {
    New-Partition -DiskNumber $disk.Number -Offset $homeOffset -Size ([int64]$homeGB * $GB) -GptType $BasicData
}
Step "format nyrf-home FAT32, label NYRF-HOME" {
    Format-Volume -Partition $homePart -FileSystem FAT32 -NewFileSystemLabel 'NYRF-HOME' `
        -AllocationUnitSize $homeUnit -Confirm:$false -Force | Out-Null
}
$sysLetter = Step 'give nyrf-system a drive letter for the copy, if Windows has not already' {
    $p = Get-Partition -DiskNumber $disk.Number -PartitionNumber $sys.PartitionNumber
    if (-not $p.DriveLetter -or [string]$p.DriveLetter -eq "`0") {
        $p | Add-PartitionAccessPath -AssignDriveLetter
        $p = Get-Partition -DiskNumber $disk.Number -PartitionNumber $sys.PartitionNumber
    }
    if (-not $p.DriveLetter -or [string]$p.DriveLetter -eq "`0") { throw 'it got no drive letter' }
    [string]$p.DriveLetter
}
Step 'copy nyrf into slot a, and boot.cfg' {
    $root = "$($sysLetter):\system"
    New-Item -ItemType Directory -Force -Path "$root\a", "$root\b" | Out-Null
    foreach ($name in 'kernel.elf', 'initrd.tar', 'manifest.txt') {
        Copy-Item -LiteralPath (Join-Path $Source $name) -Destination "$root\a\$name"
        if ((Hash "$root\a\$name") -ne (Hash (Join-Path $Source $name))) { throw "$name did not copy intact" }
    }
    [IO.File]::WriteAllText("$root\boot.cfg", (New-BootCfg), [Text.Encoding]::ASCII)
}
Step 'take the drive letter away again, and keep Windows from giving it one' {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber $sys.PartitionNumber `
        -AccessPath "$($sysLetter):\"
    Set-Partition -DiskNumber $disk.Number -PartitionNumber $sys.PartitionNumber -NoDefaultDriveLetter $true
}
Step "the loader onto the EFI system partition, mounted on $($espLetter):" {
    & mountvol "$($espLetter):" /S
    if ($LASTEXITCODE -ne 0) { throw 'mountvol /S failed' }
    try {
        New-Item -ItemType Directory -Force -Path "$($espLetter):\EFI\nyrf" | Out-Null
        Copy-Item -LiteralPath (Join-Path $Source 'nyrfboot.efi') -Destination "$($espLetter):\EFI\nyrf\nyrfboot.efi"
        if ((Hash "$($espLetter):\EFI\nyrf\nyrfboot.efi") -ne (Hash (Join-Path $Source 'nyrfboot.efi'))) {
            throw 'the loader did not copy intact'
        }
    } finally {
        & mountvol "$($espLetter):" /D
    }
}
$entry = Step 'a firmware boot entry for it' {
    $out = & bcdedit /copy '{bootmgr}' /d 'nyrf OS'
    if ($LASTEXITCODE -ne 0) { throw "bcdedit /copy failed: $out" }
    $m = [regex]::Match(($out -join ' '), '\{[0-9a-fA-F-]{36}\}')
    if (-not $m.Success) { throw "no identifier in what bcdedit said: $out" }
    $id = $m.Value
    & bcdedit /set $id path '\EFI\nyrf\nyrfboot.efi' | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'bcdedit /set path failed' }
    & bcdedit /set '{fwbootmgr}' displayorder $id $order | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'bcdedit /set {fwbootmgr} displayorder failed' }
    $id
}
Step "what was installed, for uninstall-windows.ps1, in $stateDir\install.json" {
    $p1 = Get-Partition -DiskNumber $disk.Number -PartitionNumber $sys.PartitionNumber
    $p2 = Get-Partition -DiskNumber $disk.Number -PartitionNumber $homePart.PartitionNumber
    @{ version = $version; date = (Get-Date -Format s); disk = $disk.Number; diskUniqueId = $disk.UniqueId
       systemGuid = $p1.Guid; homeGuid = $p2.Guid; bootEntry = $entry; shrunk = "$($From):"
       taken = $take } | ConvertTo-Json | Set-Content -LiteralPath "$stateDir\install.json" -Encoding ASCII
}

# Fast Startup: Windows half-hibernates at shutdown, and a FAT volume it had
# mounted - nyrf-home - changed by nyrf in between is then corrupted by it.
$fast = $null
try {
    $fast = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power' -ErrorAction Stop).HiberbootEnabled
} catch { $fast = $null }
if ($fast -eq 1) {
    Say ''
    Say 'Fast Startup is on. Windows then hibernates rather than shuts down, keeping nyrf-home mounted, and'
    Say 'changes nyrf makes there in between can be lost or corrupt the volume.'
    $a = Ask 'Turn Fast Startup and hibernation off now (powercfg /h off)? [Y/n]' 'y'
    if ($a -match '^[Yy]') {
        Step 'turn Fast Startup off' { & powercfg /h off; if ($LASTEXITCODE -ne 0) { throw 'powercfg failed' } }
    } else {
        Say '  left on. Shut Windows down with Shift held on Shut down, before starting nyrf.'
    }
}

Say ''
if ($WhatIf) {
    Say 'Dry run finished: nothing was changed.'
} else {
    Say "nyrf $version is installed."
    if ($First) {
        Say 'Restart: nyrf''s menu comes up first, and offers Windows too.'
    } else {
        Say 'Restart and press F9 (on an HP; Esc then F9 on some) for the boot menu, and pick nyrf OS.'
        Say 'Or, from Windows, once:  bcdedit /set {fwbootmgr} bootsequence ' + $entry
    }
    Say 'In nyrf, update status shows what is installed; update fetches new versions.'
}
Say "Log: $Log"
