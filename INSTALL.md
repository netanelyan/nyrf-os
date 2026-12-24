# Installing nyrf OS

nyrf installs beside Windows and Linux on the same disk. It takes space of
its own - two partitions - and adds itself to the firmware's boot menu.
Windows and Linux keep booting as they did. This guide is for a laptop like
the HP 240 G9 it was written for: UEFI, one NVMe SSD with GPT on it,
Windows 11, and a Linux beside it.

Read it to the end once before you start.

## What it puts where

```
the SSD (GPT)
├── EFI system partition    already there, shared by everyone
│   └── EFI\nyrf\nyrfboot.efi       nyrf's loader: the only file nyrf adds here
├── Windows (C:)            made smaller by the space nyrf gets, nothing else
├── nyrf-system  1 GB       FAT32, label NYRF-SYSTEM, no drive letter in Windows
│   └── system\boot.cfg             which copy of nyrf boots
│       system\a\                   one copy: kernel.elf, initrd.tar, manifest.txt
│       system\b\                   the other copy, for updates
├── nyrf-home    15 GB      FAT32, label NYRF-HOME: your files, /home/root in nyrf
├── Windows recovery, Linux ...     untouched
```

Both of nyrf's partitions are of type "Microsoft basic data", so Windows can
read them: nyrf-home shows up in Explorer as a drive. FAT32 is used because
it is the one filesystem that Windows, Linux, the firmware and nyrf can all
read and write.

What nyrf itself writes, once installed:

- **nyrf-home**, whenever you change a file.
- **nyrf-system**, only during an update, and once after the first boot of
  an update, to mark it as working.
- **Nothing else.** nyrf does not mount the EFI system partition at all.
  Every write to a disk with a partition table is checked by the kernel
  against nyrf's two partitions, and refused if it falls outside them. The
  `disks` command shows which partitions nyrf uses.

The loader writes one file, `boot.cfg` on nyrf-system: it counts down the
tries of a new update, and remembers your default when you press D in its
menu.

## Before you start

1. **Back up** what matters to you. Shrinking a partition is safe when
   Windows says it can, but this is your only disk.
2. **BitLocker.** In Windows: Settings > Privacy & security > Device
   encryption, or `manage-bde -status` in an Administrator prompt. If it is
   on, save your recovery key first (https://aka.ms/myrecoverykey). The
   installer will not run while BitLocker protects the disk: adding a boot
   entry and turning Secure Boot off would ask for that key at the next
   boot. Either turn BitLocker off (`manage-bde -off C:`, and wait until it
   says the drive is fully decrypted) or suspend it for the reboots of the
   steps below (`Suspend-BitLocker -MountPoint C: -RebootCount 2`) - and
   keep the key at hand either way.
3. **Secure Boot** must be off: nyrf's loader is not signed. On an HP: power
   on, press Esc, then F10 (BIOS Setup), Advanced (or Security) > Secure Boot
   Configuration > Secure Boot: off. Linux boots without it too; Windows 11
   does as well, but shows a reminder in Windows Security.
4. **Free space.** The installer takes 16 GB by default and leaves at least
   10 GB free on C:. Check `This PC` in Explorer; run Disk Cleanup if C: is
   short.
5. **Storage mode.** If the firmware runs the SSD through Intel RST or VMD
   ("RAID"), nyrf cannot see it; the installer checks for this and stops.
   The HP 240 G9 normally ships in AHCI mode.

## Or run it from a USB stick, and change nothing on the laptop

`nyrf-usb.img.gz` from the release is a whole disk, laid out as an install
is: the loader, nyrf-system with the system in slot a, and a 3 GiB
nyrf-home. Write it to a USB stick of 4 GB or more with
[balenaEtcher](https://etcher.balena.io) (it takes the `.gz` as it is) or
[Rufus](https://rufus.ie) (unpack it first, then write it in DD mode) -
everything on the stick is replaced. Then, with Secure Boot off (see above),
power on with F9 held and pick the stick.

nyrf reads and writes the stick as a disk of its own (USB storage, Bulk-Only:
almost every stick and USB drive), so this is a whole nyrf, kept on the
stick:

- **Your home directory is on the stick.** Files, settings, chats, games'
  saves and installed packages are there at the next boot, on this laptop
  or another one.
- **`update` updates the stick**, into its other slot, and goes back by
  itself if the new version does not come up - as an installed nyrf does.
- **Nothing on the laptop changes.** No partition is made, no boot entry
  added; the laptop's own disk is only read (nyrf writes nowhere outside its
  own partitions). Take the stick out and Windows and Linux boot as before.
- **Windows can open the stick's home**: it is FAT32, the volume labelled
  NYRF-HOME.

Switch nyrf off (`shutdown`, or the menu) before pulling the stick out:
every change is written to it as it is made, but a write under way when it
goes would be lost. A stick is slower than the laptop's SSD, so programs
start a little slower than they would from an install.

To make the image yourself, with a home of another size:
`make TOOLCHAIN=zig dist USB_HOME_MIB=8192` (the whole stick then needs to
be a little over that), and write `dist/nyrf-usb.img`.

## Installing from Windows

1. Download every file of the latest release
   (https://github.com/netanelyan/nyrf-os/releases/latest) into one folder,
   say `Downloads\nyrf`: `kernel.elf`, `initrd.tar`, `nyrfboot.efi`,
   `manifest.txt`, `install-windows.ps1`, `uninstall-windows.ps1`.
2. Open PowerShell **as Administrator** (Start, type PowerShell, right-click,
   Run as administrator), and go to that folder:

   ```powershell
   cd $env:USERPROFILE\Downloads\nyrf
   ```

3. A dry run first. It checks everything, shows the disk and the plan, and
   prints every step it would take, without changing anything:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install-windows.ps1 -WhatIf
   ```

   Read what it prints. If it stops, it says why and what to do.
4. Then the install itself. It shows the plan again and asks you to type
   `YES`:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install-windows.ps1
   ```

   `-SizeGB 24` takes more space (2 to 33 GB), `-From D` takes it from
   another partition, `-First` puts nyrf first in the boot order. It offers
   to turn off Fast Startup at the end: say yes. A Windows that hibernated
   holds nyrf-home open, and changes nyrf made there in between can be lost.
   The log's path is printed at the start and the end; a copy of the boot
   configuration from before is kept in `C:\ProgramData\nyrf`.
5. Restart, and press **F9** while the HP logo shows: the boot menu now has
   **nyrf OS**. Or, from Windows, to start nyrf at the next restart only:

   ```powershell
   bcdedit /set {fwbootmgr} bootsequence {the id the installer printed}
   ```

If the firmware ignores the new entry (some HP models boot only Windows'
own path), use F9 > "Boot From EFI File", if it is offered, and pick
`EFI\nyrf\nyrfboot.efi`; or, where BIOS Setup has a "Customized Boot"
option under its boot options, give it that path. Or run the installer
with `-First`, which puts nyrf's entry first. This has not yet been tried
on the 240 G9 itself.

## Installing from Linux

The Linux installer does the same, but never shrinks anything: make 16 GB
of unallocated space first (Windows' Disk Management, or GParted from a live
USB), then:

```sh
sudo bash install-linux.sh --dry-run
sudo bash install-linux.sh
```

It finds the disk of the EFI system partition, uses the first unallocated
region big enough, names the partitions in the GPT as well, and adds a
firmware boot entry with `efibootmgr` (last in the order unless `--first`).
If systemd-boot starts the machine - the laptop has an XBOOTLDR partition,
which suggests it does - it also adds nyrf to systemd-boot's menu
(`loader/entries/nyrf.conf`), so nyrf can be picked there.

## Starting nyrf

nyrf's loader counts down for three seconds - **any key** opens its menu:

- **nyrf OS**, the version that boots by default;
- **nyrf OS, the one before**: the version before the last update;
- **Windows Boot Manager**, **Linux** (systemd-boot, or a distribution's
  shim or GRUB): started as the firmware would start them;
- **Firmware settings**, when the firmware offers it.

Up and Down choose, Enter starts, the numbers start an entry directly, and
**D** makes the chosen entry the one that boots when nobody presses a key.
The timeout is `timeout=` in `boot.cfg`.

## Updating

In nyrf's terminal:

| command | what it does |
| --- | --- |
| `update status` | the version running, both slots, what `boot.cfg` says |
| `update check` | whether a newer release exists |
| `update` | download it, check it, write it into the other slot; then reboot |
| `update rollback` | cancel an update waiting for its reboot, or go back to the slot before |
| `update --from DIR` | the same from a folder (a release unpacked into your home) or a URL |

How it stays safe: nothing is written until every file has been downloaded
and matches the SHA-256 in the release's manifest. The new version goes into
the slot that is not running, and `boot.cfg` is told to try it **once**. The
loader checks the new files against their manifest before it boots them, and
counts the try before it does. Once the new version's desktop has been up
for five seconds, it marks itself as working and becomes the default. If it
never gets there - it crashes, hangs, or you switch off - the next boot goes
back to the version before, by itself, and `update status` says so.

The loader itself is not updated by `update`. When a release says the loader
changed, run the installer's last step again by hand, or reinstall.

## Files between Windows and nyrf

nyrf-home is a drive in Windows' Explorer (label NYRF-HOME): copy files in
and out. Leave nyrf-system alone; it has no drive letter for that reason.

## If something goes wrong

- **nyrf does not start**: press F9 and start Windows or Linux; nothing of
  theirs was changed. In nyrf's menu, try the version before.
- **"neither slot of \system can be booted"**: both copies are damaged.
  Boot Windows and install again.
- **BitLocker asks for the recovery key**: type it in (from
  https://aka.ms/myrecoverykey); Windows then carries on as before.

## Removing nyrf

```powershell
powershell -ExecutionPolicy Bypass -File .\uninstall-windows.ps1 -WhatIf
powershell -ExecutionPolicy Bypass -File .\uninstall-windows.ps1
powershell -ExecutionPolicy Bypass -File .\uninstall-windows.ps1 -RemovePartitions -GiveBackTo C
```

The first form only shows what it would do. The second removes the boot
entry and the loader, and keeps both partitions and your files. The third
also deletes the partitions - after you type DELETE - and gives the space
back to C:.

## Making a release (for the developer)

```sh
git tag v0.1.0 && git push --tags
```

That is the whole procedure. `.github/workflows/release.yml` builds nyrf on
GitHub's Ubuntu runner (`make TOOLCHAIN=clang dist`) and attaches the
kernel, the initrd, the loader, `manifest.txt`, the USB image and the
installers to the release. Every installed nyrf finds it with `update`.
