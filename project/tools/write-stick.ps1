<#
.SYNOPSIS
  Writes nyrf's USB image to a USB stick, and reads it back to check it.

.DESCRIPTION
  Everything on the stick is replaced. The disk is checked before a byte
  is written: it must be on USB, must not be the disk Windows boots or runs
  from, and must be at least as big as the image - anything else is
  refused. Then its partitions are removed (so Windows lets go of them), the
  image is written sector by sector, and the whole of it is read back and
  compared, by SHA-256, with the file.

  Run it as Administrator. With no -DiskNumber it lists the USB disks there
  are and writes nothing.

.EXAMPLE
  tools\write-stick.ps1                     # which disks are USB sticks
  tools\write-stick.ps1 -DiskNumber 1       # asks you to type ERASE first
  tools\write-stick.ps1 -DiskNumber 1 -VerifyOnly   # only compares the stick with the image
#>
param(
    [int]$DiskNumber = -1,
    [string]$Image = "",
    [switch]$Yes,
    [switch]$VerifyOnly,
    [string]$Log = ""
)
$ErrorActionPreference = "Stop"
$project = Split-Path -Parent $PSScriptRoot
if ($Image -eq "") { $Image = Join-Path $project "dist\nyrf-usb.img" }
if ($Log -ne "") { Start-Transcript -Path $Log -Force | Out-Null }

function Stop-With([string]$why) {
    Write-Host "write-stick: $why" -ForegroundColor Red
    if ($Log -ne "") { Stop-Transcript | Out-Null }
    exit 1
}

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Stop-With "run this as Administrator" }
if (-not (Test-Path $Image)) { Stop-With "no image at $Image (make TOOLCHAIN=zig dist builds it)" }
$imageSize = (Get-Item $Image).Length
if ($imageSize % 512 -ne 0) { Stop-With "the image is not a whole number of sectors" }

if ($DiskNumber -lt 0) {
    Write-Host "USB disks:"
    Get-Disk | Where-Object BusType -eq "USB" | Format-Table Number, FriendlyName,
        @{ n = "GB"; e = { [math]::Round($_.Size / 1GB, 1) } }, PartitionStyle, IsBoot, IsSystem -AutoSize
    Write-Host "Then: write-stick.ps1 -DiskNumber N"
    if ($Log -ne "") { Stop-Transcript | Out-Null }
    exit 0
}

$disk = Get-Disk -Number $DiskNumber -ErrorAction SilentlyContinue
if ($null -eq $disk) { Stop-With "there is no disk $DiskNumber" }
if ($disk.BusType -ne "USB") { Stop-With "disk $DiskNumber is on $($disk.BusType), not USB: refused" }
if ($disk.IsBoot -or $disk.IsSystem) { Stop-With "disk $DiskNumber is the one Windows boots or runs from: refused" }
if ($disk.Size -lt $imageSize) {
    Stop-With ("disk {0} holds {1:N1} GB; the image needs {2:N1} GB" -f $DiskNumber, ($disk.Size / 1GB), ($imageSize / 1GB))
}
$letters = (Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue |
    Where-Object DriveLetter | ForEach-Object { "$($_.DriveLetter):" }) -join " "
Write-Host ("disk {0}: {1}, {2:N1} GB on USB, now {3}{4}" -f $DiskNumber, $disk.FriendlyName, ($disk.Size / 1GB),
    $disk.PartitionStyle, $(if ($letters) { " ($letters)" } else { "" }))
Write-Host ("image: {0}, {1:N2} GB" -f $Image, ($imageSize / 1GB))
if (-not $Yes -and -not $VerifyOnly) {
    $answer = Read-Host "Everything on disk $DiskNumber will be erased. Type ERASE to go on"
    if ($answer -ne "ERASE") { Stop-With "nothing written" }
}

# The image's SHA-256, to check the stick against.
Write-Host "Hashing the image..."
$imageHash = (Get-FileHash -Algorithm SHA256 -Path $Image).Hash

$device = "\\.\PhysicalDrive$DiskNumber"
$chunk  = 4MB
$buffer = New-Object byte[] $chunk

if (-not $VerifyOnly) {
    # Windows lets go of the stick's volumes once it has no partitions.
    Write-Host "Removing the stick's partitions..."
    if ($disk.IsReadOnly) { Set-Disk -Number $DiskNumber -IsReadOnly $false }
    if ($disk.IsOffline) { Set-Disk -Number $DiskNumber -IsOffline $false }
    if ($disk.PartitionStyle -ne "RAW") { Clear-Disk -Number $DiskNumber -RemoveData -RemoveOEM -Confirm:$false }

    $src    = [System.IO.File]::OpenRead($Image)
    $dst    = New-Object System.IO.FileStream($device, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite,
        [System.IO.FileShare]::ReadWrite, $chunk, [System.IO.FileOptions]::WriteThrough)
    $done   = 0
    $t0     = Get-Date
    try {
        while ($done -lt $imageSize) {
            $n = $src.Read($buffer, 0, $chunk)
            if ($n -le 0) { break }
            if ($n % 512 -ne 0) { $n += 512 - ($n % 512) } # the last piece, to a whole sector
            $dst.Write($buffer, 0, $n)
            $done += $n
            $pct = [int](100 * $done / $imageSize)
            Write-Progress -Activity "Writing nyrf to disk $DiskNumber" -Status ("{0:N0} of {1:N0} MB" -f ($done / 1MB), ($imageSize / 1MB)) -PercentComplete ([math]::Min($pct, 100))
        }
        $dst.Flush($true)
    } finally {
        $src.Close()
        $dst.Close()
    }
    $secs = ((Get-Date) - $t0).TotalSeconds
    Write-Host ("Written: {0:N0} MB in {1:N0} s ({2:N1} MB/s)" -f ($done / 1MB), $secs, ($done / 1MB / [math]::Max($secs, 1)))

}

# Read back exactly the image's length and compare.
Write-Host "Reading it back to check..."
$sha  = [System.Security.Cryptography.SHA256]::Create()
$rd   = New-Object System.IO.FileStream($device, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
    [System.IO.FileShare]::ReadWrite, $chunk, [System.IO.FileOptions]::None)
$left = $imageSize
try {
    while ($left -gt 0) {
        $want = [int][math]::Min([int64]$chunk, [int64]$left)
        $n = $rd.Read($buffer, 0, $want)
        if ($n -le 0) { break }
        [void]$sha.TransformBlock($buffer, 0, $n, $null, 0)
        $left -= $n
        Write-Progress -Activity "Checking disk $DiskNumber" -Status ("{0:N0} MB left" -f ($left / 1MB)) -PercentComplete ([int](100 - 100 * $left / $imageSize))
    }
    [void]$sha.TransformFinalBlock($buffer, 0, 0)
} finally {
    $rd.Close()
}
$stickHash = ([BitConverter]::ToString($sha.Hash)).Replace("-", "")
Update-Disk -Number $DiskNumber -ErrorAction SilentlyContinue
if ($left -ne 0 -or $stickHash -ne $imageHash) {
    Stop-With "the stick does not read back as the image: write it again, or try another stick"
}
Write-Host "Checked: the stick reads back exactly as the image (SHA-256 $($imageHash.Substring(0, 16))...)." -ForegroundColor Green
Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue | Format-Table PartitionNumber,
    @{ n = "MB"; e = { [math]::Round($_.Size / 1MB) } }, GptType -AutoSize
Write-Host "Done. Boot from it: power on holding F9 and choose the USB stick (Secure Boot off first)."
if ($Log -ne "") { Stop-Transcript | Out-Null }
exit 0
