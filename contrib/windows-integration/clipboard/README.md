# Native clipboard for Tart Windows ARM64

This is a local build of the SPICE Windows guest agent. It works with the existing Tart `vdservice` service and signed VirtIO serial driver. The Windows executable is a user-mode component. Its SHA-256 is in `SHA256SUMS`.

Apple's native SPICE attachment sends large clipboard replies in multiple chunks on logical port 2. The previous Windows agent assumed all multipart messages arrived on logical port 1. It treated the continuation as a fresh header, exited, and eventually exhausted the service's retry budget. The patch keeps a separate receive buffer for each port. Clipboard replies follow the Linux guest agent's framing. Each reply uses one client-port frame, streamed to the serial driver in writes of up to 2,048 bytes.

## Install and verify

Use an elevated PowerShell process in the target Windows ARM64 VM. Provide the MAC address of that VM's adapter and the path to the supplied `vdagent.exe`.

```powershell
.\manage-agent.ps1 -Action Install -ExpectedMacAddress 'AA-BB-CC-DD-EE-FF' -Payload 'C:\path\vdagent.exe'
.\manage-agent.ps1 -Action Verify -ExpectedMacAddress 'AA-BB-CC-DD-EE-FF'
```

The script validates the existing vendor service and agent files, preserves the vendor agent beside the installed copy as `vdagent.vendor.exe`, and restarts the existing service. The service starts automatically at boot. Run the script through your existing trusted PowerShell runner if the Windows script policy requires it.

```powershell
.\manage-agent.ps1 -Action Rollback -ExpectedMacAddress 'AA-BB-CC-DD-EE-FF'
```

Rollback restores the verified vendor executable and leaves the service stopped until its next automatic boot or an explicit start.

## Build and source

`patched-source.tar.gz` contains the complete patched source and pinned SPICE dependencies. `clipboard-reassembly.patch` is the reviewable diff against [nefarius/vd_agent at 2d77558](https://github.com/nefarius/vd_agent/tree/2d77558aed4acb841c23f049ea31c2603e0f882e). It uses spice-common at `05c0c26839e88e6d0cc5452f49c40e38543c8f97` and spice-protocol at `ce0c4211e6f16c66477934cc42e70fa0988ca7f0`.

On macOS with CMake and Ninja, run `./rebuild.sh`. It downloads and checks a pinned [LLVM-MinGW 20261117](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261117) toolchain. Use `./rebuild.sh /path/to/rebuilt-vdagent.exe /path/to/extracted/toolchain` to reuse an existing toolchain. The included Windows binary was reproduced byte for byte from the source archive.

The test source covers a split message header, interleaved valid messages on both ports, multipart payloads greater than 64 KiB, and reconnect cleanup. To run it on macOS, extract the source archive into the package directory and run the commands below.

```sh
xcrun clang++ -std=c++17 -fsanitize=address,undefined \
  -Iupstream/vdagent -Iupstream/spice-protocol \
  test-multipart.cpp -o /tmp/tart-test-multipart
/tmp/tart-test-multipart
```

See the three `COPYING-*` files for applicable licenses and notices.
