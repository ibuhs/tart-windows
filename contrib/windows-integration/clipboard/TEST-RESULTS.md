# Clipboard test results

Tested Windows 11 ARM64 in the Tart native window on the Mac. All transfers used synthetic text with Unicode and line breaks and required an exact match after normalizing Windows line endings.

| Agent | Direction | Synthetic UTF-8 size | Result |
| --- | --- | ---: | --- |
| UTM SPICE 0.10.0.0 | Mac → Windows | 88,512 bytes | Failed. The parser rejected continuation chunks and the service exhausted its restart budget. |
| Patched | Mac → Windows | 124 bytes | Passed |
| Patched | Mac → Windows | 88,512 bytes | Passed repeatedly |
| Patched | Windows → Mac | 128 bytes | Passed repeatedly |
| Patched | Windows → Mac | 32,398 bytes | Passed |
| Patched | Windows → Mac | 88,516 bytes | Passed twice while alternating transfer sizes and directions |

The final installer reported the expected binary, preserved backup, running Automatic service, and active Windows agent. The same rollback script, with the prior candidate's checksum, restored the original vendor binary on the clone before replacement. The final service and agent remained running after the alternating transfers. The service's automatic startup was also verified in a clone reboot using the earlier candidate.

The native C++ test passed with AddressSanitizer and UndefinedBehaviorSanitizer. The independent rebuild produced a byte-identical ARM64 Windows executable. The tests covered text formats only.
