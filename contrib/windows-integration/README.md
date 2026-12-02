# Native Windows desktop integration

The Mac window accepts Finder files and folders when a Windows VM has a writable directory named `Windows Shared` on the default VirtIO-FS device. Drop items anywhere on the VM canvas, then open `Z:\Windows Shared` in Windows. Tart copies in the background and shows the result at the top of the window. Choose **Control → Show Windows Shared in Finder** to open the destination on the Mac.

On a name collision Tart keeps the existing item and gives the new copy a suffix such as `report 2.pdf`. It stages each item on the destination volume before publishing it. A failed item gets an error, and successfully copied items from the same drop remain available. Use ordinary files and folders with Windows-compatible names. Symbolic links, including links inside dropped folders, are rejected.

## Build the Mac app

`native-window.patch` applies to Mustafa Akın’s `windows-guest-extras` commit `e4c623c3fa1f81f9f9befc6cdc16f54b86b6ef47`. It includes the native display changes used by this project and the Finder drop target. The following commands build in a fresh directory. Run them from this checkout in a Mac terminal with Xcode and its command-line tools installed.

```zsh
integration="$PWD/contrib/windows-integration"
build_dir=$(mktemp -d)
git clone --branch windows-guest-extras https://github.com/mustafaakin/tart.git "$build_dir/tart"
cd "$build_dir/tart"
git checkout --detach e4c623c3fa1f81f9f9befc6cdc16f54b86b6ef47
git apply "$integration/native-window.patch"
./scripts/package-windows-preview.sh 0.1.0
codesign --verify --deep --strict dist/windows-preview/tart.app
```

This creates an ad-hoc signed `dist/windows-preview/tart.app`. The installed launcher in this checkout uses `dist/windows-local/tart.app` and supplies the configured share path. For a separate test VM, pass `--dir "Windows Shared:/absolute/path/to/share"` to the new app’s `run` command.

## Install or restore the Windows clipboard agent

The `clipboard` directory contains the ARM64 guest agent, its source, and the installer. Copy that directory into the Windows VM. From an elevated PowerShell window, follow the install and verify commands in the [clipboard guide](clipboard/README.md). The installer checks the target VM and saves the original guest executable before replacement. For this daily VM the expected adapter address is `62-06-AC-7E-93-79`.

The patch uses the existing VirtIO serial driver and automatic `vdservice` service. To revert the Windows component, use the rollback command in the clipboard guide. To revert the Mac component, shut down Windows, restore the saved `tart.app` from the pre-install directory in `~/.tart-windows/backups`, and reopen **Start Windows.command**.
