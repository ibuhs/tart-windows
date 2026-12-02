# Tart Camera

Use the Anker PowerConf C200 from Windows 11 ARM64 in Tart’s native VM window. The Mac app sends video to a Windows virtual camera at **640 × 480, 15 fps** over the VM’s private network. The Mac controls when the camera can be used, and Windows registers it for the signed-in user.

## Set up on the Mac

You need Apple silicon with macOS 14 or later, Xcode or its Command Line Tools, and the VM running on Tart’s private shared network. On Windows, run `Get-NetAdapter | Format-Table Name, Status, MacAddress` to identify the Tart VM adapter’s MAC address. On the Mac, use the IPv4 address of the bridge serving that VM. `ipconfig getifaddr bridge100` shows the address when the bridge is named `bridge100`.

From this package directory in the Mac terminal, build the app and generate a private pairing. Substitute your bridge address and guest MAC in the last command.

```sh
mkdir -p "$HOME/Applications"
./host/build.sh "$HOME/Applications/Tart Camera.app"

state="$HOME/Library/Application Support/Tart Camera/win11-arm"
transfer="$HOME/Library/Application Support/Tart Camera/transfer"
mkdir -p -m 700 "$transfer"
python3 setup/pair.py --state "$state" --guest-config "$transfer/camera.config" \
  --host YOUR_MAC_BRIDGE_IP --mac YOUR_WINDOWS_ADAPTER_MAC
```

The Mac keeps the TLS private key. Transfer only `camera.config` to the Windows user’s home directory over your private SSH connection. For example, run `scp "$transfer/camera.config" YOUR_WINDOWS_USER@YOUR_WINDOWS_VM_IP:camera.config` from the Mac. This file holds a pairing token and certificate fingerprint. Keep it out of shared folders and delete the staging copies after installation. To pair a separate VM, use a separate state directory and open the Mac app with `--state-dir` pointing to that directory.

## Install in Windows

Copy the package’s `bin`, `setup`, and `SHA256SUMS` into a local Windows folder. Open **Windows PowerShell as administrator** while signed in as the Windows user who will use the camera. Change to that folder and run the commands below. The execution policy change applies to this PowerShell process. Use the same VM adapter MAC as in the Mac pairing.

```powershell
Set-ExecutionPolicy -Scope Process RemoteSigned
$guestMac = 'YOUR_WINDOWS_ADAPTER_MAC'
$payload = (Resolve-Path .\bin).Path
$sums = @{}
Get-Content .\SHA256SUMS | ForEach-Object {
    $hash, $path = $_ -split '\s+', 2
    $sums[$path] = $hash
}

.\setup\manage-relay.ps1 -Action Install -ExpectedMacAddress $guestMac -Folder $payload -ConfigPath "$env:USERPROFILE\camera.config"
.\setup\manage-camera.ps1 -Action Install -ExpectedMacAddress $guestMac -PayloadDirectory $payload -SourceSha256 $sums['bin/TartCameraSource.dll'] -ControlSha256 $sums['bin/TartCameraCtl.exe']
```

The relay starts with Windows and listens on guest loopback. It connects to the Mac’s private bridge only when the virtual camera requests frames, using the paired certificate fingerprint and token. The scripts install the Media Foundation source and register **Tart Camera** for the current Windows user.

## Test and use

1. Open **Tart Camera** on the Mac. Sharing starts off. Click **Send Test Pattern**.
2. In Windows, open **Camera** and switch to **Tart Camera**. You should see moving gray bars. To check the test pattern from PowerShell instead, run `.\setup\manage-camera.ps1 -Action Verify -ExpectedMacAddress $guestMac`.
3. On the Mac, click **Share Live Camera** and allow camera access when macOS asks. Open or reselect **Tart Camera** in the Windows app that needs video. The Mac camera starts when Windows requests frames.
4. Click **Stop Sharing** from the Mac window or menu bar to stop sending video. Windows shows an offline slate when the feed is unavailable. Choose a separate microphone in Windows if your app needs audio.

### If the Windows Camera preview stays blank

First select **Send Test Pattern** on the Mac. If Windows Camera stays blank while the Mac reports **Test pattern · Sending moving bars**, close Windows Camera and any other Windows app using the device. Windows locks its advanced camera settings while the camera is in use.

In Windows, open **Settings → Bluetooth & devices → Cameras → Tart Camera (Windows Virtual Camera)**. Under **Advanced camera options**, choose **Edit**. Enable **Allow multiple apps to use camera at the same time** and **Turn on basic camera**, then click **Apply**. Reopen Windows Camera and check for moving bars. This combination restored the preview on `win11-arm`. Both options apply to this virtual camera and can be changed again with Camera closed.

Choose **Share Live Camera** on the Mac. **Live camera · Sending video** appears once the Anker delivers its first usable frame to the bridge. **Live camera · Waiting for Windows** means sharing is enabled and the bridge is waiting for a Windows app to request video.

## Remove or rebuild

To remove the integration, stop sharing on the Mac and close Windows apps using the camera. In the same elevated PowerShell prompt, run:

```powershell
.\setup\manage-camera.ps1 -Action Uninstall -ExpectedMacAddress $guestMac
.\setup\manage-relay.ps1 -Action Remove -ExpectedMacAddress $guestMac
```

Quit **Tart Camera.app**. To remove the Mac files, move that app and the pairing directory you created for this VM to the Trash.

To rebuild the Windows components, install Visual Studio with **Desktop development with C++**, the ARM64 MSVC build tools, and Windows SDK 10.0.26100 or later. Open an ARM64 Developer Command Prompt and run `windows\build.cmd` from this directory. The output is under `build\windows`. When installing rebuilt files, point the helpers to that directory and pass the SHA-256 of each build from `Get-FileHash`. For the relay, use `-RelaySha256` with the same digest for Install, Verify, and Remove.

The Windows Media Foundation source adapts Simon Mourier’s [VCamSample at 58b6d4b](https://github.com/smourier/VCamSample/tree/58b6d4b0e0c2c97fdffd66d23e7c8da6b89f570d). Its MIT notice is in `LICENSE-VCAMSAMPLE`.
