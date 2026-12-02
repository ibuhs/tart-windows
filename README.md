<img src="https://github.com/openai/tart/raw/main/Resources/TartSocial.png"/>

*Tart* is a virtualization toolset to build, run and manage macOS and Linux virtual machines (VMs) on Apple Silicon.
Built by CI engineers for your automation needs. Here are some highlights of Tart:

* Tart uses Apple's own `Virtualization.Framework` for [near-native performance](https://browser.geekbench.com/v5/cpu/compare/20382844?baseline=20382722).
* Push/Pull virtual machines from any OCI-compatible container registry.
* Use Tart Packer Plugin to automate VM creation.
* Easily integrates with any CI system.

Many companies are using Tart in their internal setups. Here are just a few of them:

<p align="center">
  <a href="https://atlassian.com/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/Atlassian.png" height="65"/>
  </a>
  <a href="https://www.figma.com/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/Figma.png" height="65"/>
  </a>
  <a href="https://mullvad.net/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/Mullvad.png" height="65"/>
  </a>
  <a href="https://krisp.ai/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/Krisp.png" height="65"/>
  </a>
  <a href="https://testingbot.com/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/TestingBot.png" height="65"/>
  </a>
  <a href="https://symflower.com/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/Symflower.png" height="65"/>
  </a>
  <a href="https://transloadit.com/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/Transloadit.png" height="65"/>
  </a>
  <a href="https://cirrus-ci.org/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/CirrusCI.png" height="65"/>
  </a>
  <a href="https://www.pitsdatarecovery.net/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/PITSGlobalDataRecoveryServices.png" height="65"/>
  </a>
  <a href="https://expo.dev/" target=_blank>
    <img src="https://github.com/openai/tart/raw/main/Resources/Users/Expo.png" height="65"/>
  </a>
</p>

**Note:** If your company or project is using Tart please consider [sharing with the community](https://github.com/openai/tart/discussions/857).

## Windows 11 ARM64 on this Mac

Thanks to Mustafa Akın (`mustafaakin`) for getting Windows 11 and Windows Server 2025 running in Tart on Apple Silicon. This setup builds on his Windows guest work, including the UEFI framebuffer driver and the unattended ARM64 installer. [Tart fork](https://github.com/mustafaakin/tart/tree/windows-guest-extras) · [Technical write-up](https://mustafaakin.dev/blog/windows-on-tart/)

Open `dist/windows-local/Start Windows.command` in Finder to start the existing `win11-arm` VM. The launcher uses the locally patched Tart app and `~/.tart-windows`. In Windows, open **File Explorer → This PC** to see the Mac volumes under **Network locations**. For everyday file transfers, open **Windows Shared** on either desktop. Both shortcuts open the same Mac folder.

### What Windows can open

| Mac folder or mounted volume | Windows path | Verified access on this Mac |
| --- | --- | --- |
| `~/Windows Shared` | `Z:\Windows Shared` | Read and write |
| `/Volumes/8TB` | `Z:\8TB` | USB disk, read and write |
| `/Volumes/Storage` | `Z:\Storage` | SMB share, read and write |
| `/Volumes/TimeMachineFiles` | `Z:\TimeMachineFiles` | SMB share, read and write at the root |
| `/Volumes/Data` | `Z:\Data` | Opens in Windows. The current SMB account cannot write at the root. |
| `/Volumes/ExFAT` | `Z:\ExFAT` | Opens in Windows. The current SMB account cannot write at the root. |

Tart groups named folders on one VirtIO-FS drive. Explorer labels it `com.apple.virtio-fs.automount (Z:)`. Each **Network locations** entry is a shortcut to one of its folders. Explorer’s space bar for `Z:` reports the shared filesystem root. For free space on an individual USB or network volume, use **Get Info** on that volume in Finder.

### Add a Mac folder

1. Open `dist/windows-local/Start Windows.command` in a text editor. In its `stopped` branch, add a line immediately after `shares=(--dir "Windows Shared:$shared_folder")`. For example, to expose an existing Mac folder named `Projects`, use the following line.

   ```zsh
   shares+=(--dir "Projects:$HOME/Projects")
   ```

   For a read-only share, append `:ro` inside the same argument, as in `shares+=(--dir "Reference:$HOME/Reference:ro")`. Give each share a unique name and keep the default mount tag. The local display helper uses the same device for `TartDisplayHint`.

2. Save your Windows work and use **Start → Power → Shut down**. Once the Tart window closes, open **Start Windows.command** again. Tart reads the share list when its Mac process starts. A restart from the Windows Start menu alone keeps the previous list.
3. Enter `Z:\Projects` in Explorer’s address bar. To remove a share, delete its line from the launcher and repeat the shutdown and relaunch.

### Add a mounted USB disk or SMB share

Mount the volume in Finder before launching Windows. If macOS prompts Tart for **Removable Volumes** or **Network Volumes** access, allow the class of volume you want to share. The launcher checks the selected mounts at startup. After connecting a drive mid-session, shut down Windows and relaunch Tart to pick it up.

**USB disk.** Get its identity on the Mac, substituting its Finder name for `Photos`.

```zsh
diskutil info -plist "/Volumes/Photos" | plutil -extract VolumeUUID raw -
```

Copy the launcher's `usb_mount=...` lookup and its following `if ... fi` block, keeping the existing block for `8TB`. In the copy, replace the UUID with the value above and change `"8TB:$usb_mount"` to `"Photos:$usb_mount"`. Looking up the UUID also finds the disk if Finder changes its mount point. If the disk is absent, the launcher skips it.

**SMB share.** On the Mac, use **Finder → Go → Connect to Server** and mount the share with an account that has the access you need. Run `/sbin/mount -t smbfs` to see the server, share name and mount point. For another share named `Media` on the same server as `Storage`, add `|/Volumes/Media` before the closing `)` of the launcher's `case` line that lists the approved mount points. The existing endpoint check matches the server and share name. For a share on a different server, add a separate case with its own endpoint check. Share only the individual mount roots you choose.

After relaunching, enter `Z:\Photos` or `Z:\Media` in Windows. If a write fails, try creating a file at the same location in Finder. A share exposed read/write by Tart still uses the Mac’s filesystem and SMB permissions. To enable writes on `Data` or `ExFAT`, the SMB account needs write access on the server.

### Show a new share under This PC

In Windows Explorer, open `shell:NetHood` from the address bar. Right-click an empty area, choose **New → Shortcut**, enter the full folder path such as `Z:\Projects`, and name it **Projects**. Open **This PC** and refresh with **F5**. The entry appears under **Network locations** for the signed-in Windows user. Removing the shortcut there leaves the Mac files in place.

The equivalent Windows PowerShell commands below add a shortcut for `Projects`. Change the name and target for another folder. If Windows assigned another drive letter, use the letter shown for the VirtIO-FS drive.

```powershell
$name = 'Projects'
$target = 'Z:\Projects'
$folder = [Environment]::GetFolderPath('NetworkShortcuts')
$path = Join-Path $folder "$name.lnk"
if ((Test-Path -LiteralPath $path) -or (Test-Path -LiteralPath (Join-Path $folder $name))) {
    throw "A location named $name already exists."
}
$link = (New-Object -ComObject WScript.Shell).CreateShortcut($path)
$link.TargetPath = $target
$link.Save()
```

### Copy text and drag files into Windows

For text, use **⌘C / ⌘V** in a Mac app and **Ctrl+C / Ctrl+V** in a Windows app. The local ARM64 SPICE agent handles long Unicode text through the native Tart console.

For files, drag one or more Finder files or folders onto the running Tart window. A message at the top reports the result. Open **Windows Shared** on the Windows desktop or enter `Z:\Windows Shared` in Explorer to find the copies. Tart preserves folder contents and adds a number to duplicate names, such as `report 2.pdf`. To copy a file back to the Mac, paste it into the same folder from Windows and choose **Control → Show Windows Shared in Finder** on the Mac.

The clipboard installer, rollback procedure, and Mac build instructions are in the [native Windows integration guide](contrib/windows-integration/README.md).

### Use the Anker webcam in Windows

Open **Tart Camera** on the Mac and choose **Send Test Pattern**. Select **Tart Camera** in the Windows app to see the moving bars. Choose **Share Live Camera** on the Mac to switch to live video, and allow camera access when macOS asks. **Stop Sharing** disconnects the video feed. The virtual camera supplies 640 × 480 video at a nominal 15 fps over the VM’s paired private connection. See the [camera setup and removal guide](contrib/windows-integration/camera/README.md).

### Check the Windows integration

- **Missing share.** If `Z:` is present, check the Mac mount, launcher arguments and shutdown/relaunch sequence. To find the current guest drive letter, run `Get-CimInstance Win32_LogicalDisk | Where-Object FileSystem -eq 'VirtIO-FS' | Select-Object DeviceID, VolumeName`. If no drive appears, run `Get-Service VirtioFsSvc` in Windows. This build uses the ARM64 VirtIO-FS driver, WinFsp and the automatic `VirtioFsSvc` service. The local capacity fix and vendor-service restore procedure are in `dist/windows-local/shared-folder-capacity/Recovery.md`.
- **Display.** Resize the native Tart window or enter full screen after Windows sign-in. The patched display driver and logon helper on `win11-arm` apply the window size within a 32 MiB framebuffer. Setup and rollback are in `dist/windows-local/adaptive-display/README.md`. The guest display driver provides a 2D desktop.
- **Clipboard service.** Run `Get-Service vdservice` in Windows. If it has stopped, run `Start-Service vdservice` from an elevated PowerShell prompt. The integration guide covers verifying the patched agent and restoring the vendor version.

### Increase RAM or system disk size

Save your work in Windows and choose **Start → Power → Shut down**. In a Mac terminal, run the following from the root of this checkout. Wait until `State` shows `stopped` before changing either setting.

```zsh
export TART_HOME="$HOME/.tart-windows"
tart_bin="$PWD/dist/windows-local/tart.app/Contents/MacOS/tart"
"$tart_bin" get win11-arm
df -h "$TART_HOME"
```

Choose either change or apply both. The examples start from this VM’s 4 GiB of RAM and 64 GB virtual disk.

| Change | Mac command | Result |
| --- | --- | --- |
| Increase RAM | `"$tart_bin" set win11-arm --memory 8192` | 8 GiB total. Tart takes memory in MiB (1 GiB = 1024 MiB). |
| Grow the Windows system disk | `"$tart_bin" set win11-arm --disk-size 80` | 80 GB total, a 16 GB increase from 64 GB. Disk sizes use decimal GB and can only grow. |

Leave enough RAM for macOS and check the available space on the Mac volume holding the VM. The raw disk image uses more host storage as Windows writes data. In `tart get`, `Disk` is the virtual capacity and `Size` is the space currently allocated on the Mac.

Run `"$tart_bin" get win11-arm` again to check the new settings, then reopen **Start Windows.command** so your shared folders mount. In Windows, verify RAM in **Task Manager → Performance → Memory** and disk space in **File Explorer → This PC → Windows (C:)**. The fork’s startup task grows `C:` into adjacent unallocated space. Windows displays an 80 GB virtual disk as about 74.5 GiB before the EFI and other partitions.

If `C:` still shows its old size after boot, open PowerShell as Administrator. Check the current partition size and the largest size Windows can use.

```powershell
(Get-Partition -DriveLetter C).Size
(Get-PartitionSupportedSize -DriveLetter C).SizeMax
```

Both values are in bytes. If the maximum includes the extra space you requested, rerun the installed task with `Start-ScheduledTask -TaskPath '\Tart\' -TaskName 'Extend system disk'` and recheck. If the maximum is still near the old size and Tart shows a larger disk, open **Disk Management** (`diskmgmt.msc`) to see whether another partition sits between `C:` and the unallocated space.

### Create a separate Windows VM

From the root of this prepared checkout, use a **new VM name** and an English Windows 11 ARM64 installer ISO. The existing daily VM already has Windows installed.

```zsh
export TART_HOME="$HOME/.tart-windows"
tart_bin="$PWD/dist/windows-local/tart.app/Contents/MacOS/tart"
iso="$HOME/Downloads/Installers/Windows 11/Windows11_Client_arm64_en-us_26300_9457.iso"
"$tart_bin" create win11-fresh --from-iso "$iso" --disk-size 64
"$tart_bin" run win11-fresh --dir "Windows Shared:$HOME/Windows Shared"
```

The fork installs Windows with WinPE and DISM and prepares the guest sharing drivers. The native resize driver, clipboard service and This PC shortcuts described above are local additions to `win11-arm`. The launcher and app in `dist/windows-local` are local build products. For a fresh source build, the fork’s `windows-guest-extras` branch contains `scripts/package-windows-preview.sh` and the Windows installation section of `docs/quick-start.md`.

## Usage

Try running a Tart VM on your Apple Silicon device running macOS 13.0 (Ventura) or later (will download a 25 GB image):

```bash
brew install openai/tools/tart
tart clone ghcr.io/cirruslabs/macos-tahoe-base:latest tahoe-base
tart run tahoe-base
```

Please check the [official documentation](https://tart.run) for more information and/or feel free to use [discussions](https://github.com/openai/tart/discussions)
for remaining questions.
