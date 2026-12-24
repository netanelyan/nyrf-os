<#
.SYNOPSIS
  Boots nyrf's USB stick image in QEMU, in a window, as a stick: the way it
  will run from a real one, before writing one.

.DESCRIPTION
  Copies dist\nyrf-usb.img (make TOOLCHAIN=zig dist) to build\try-stick.img
  the first time, or with -Fresh, so the image to flash stays as it was
  made, and boots the copy on UEFI firmware (OVMF) from a USB stick on an
  xHCI controller, with a network (QEMU's NAT, as an Intel e1000) and four
  CPUs. What you change in nyrf is kept in the copy from one run to the
  next, as it would be on the stick. Sound is off unless -Sound is given.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\try-stick.ps1
  powershell -ExecutionPolicy Bypass -File tools\try-stick.ps1 -Fresh -Sound
#>
param(
    [string]$Image = "dist\nyrf-usb.img",
    [switch]$Fresh,
    [switch]$Sound,
    [string]$Memory = "2G",
    [string]$Qemu = "C:\msys64\clang64\bin\qemu-system-x86_64.exe",
    [string]$Firmware = "C:\msys64\clang64\share\qemu\edk2-x86_64-code.fd",
    [string]$Vars = "C:\msys64\clang64\share\qemu\edk2-i386-vars.fd",
    [string]$Display = ""
)
$ErrorActionPreference = "Stop"
$project = Split-Path -Parent $PSScriptRoot
Set-Location $project

if (-not (Test-Path $Image)) {
    Write-Host "No $Image yet: build it with  make TOOLCHAIN=zig dist  (in Git Bash, in project\)"
    exit 1
}
New-Item -ItemType Directory -Force build | Out-Null
$stick = "build\try-stick.img"
$fw    = "build\try-stick-vars.fd"
if ($Fresh -or -not (Test-Path $stick)) {
    Write-Host "Copying $Image to $stick (a fresh stick)..."
    Copy-Item $Image $stick -Force
    Copy-Item $Vars $fw -Force
}
if (-not (Test-Path $fw)) {
    Copy-Item $Vars $fw -Force
}

$qemuArgs = @(
    "-machine", "q35", "-accel", "whpx", "-accel", "tcg", "-m", $Memory, "-smp", "4", "-cpu", "qemu64,-svm",
    "-drive", "if=pflash,format=raw,readonly=on,file=$Firmware",
    "-drive", "if=pflash,format=raw,file=$fw",
    "-device", "qemu-xhci,id=usbhc",
    "-drive", "file=$stick,if=none,id=stick,format=raw",
    "-device", "usb-storage,bus=usbhc.0,drive=stick,bootindex=0",
    "-nic", "user,model=e1000",
    "-serial", "file:build\try-stick-serial.log"
)
if ($Sound) {
    $qemuArgs += @("-audiodev", "dsound,id=snd0", "-device", "ich9-intel-hda", "-device", "hda-output,audiodev=snd0")
}
if ($Display -ne "") {
    $qemuArgs += @("-display", $Display)
}
Write-Host "Booting $stick as a USB stick (the serial log goes to build\try-stick-serial.log)."
Write-Host "Close the window, or type shutdown in nyrf's terminal, to stop."
& $Qemu @qemuArgs
