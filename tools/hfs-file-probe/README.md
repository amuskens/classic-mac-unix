# HFS File Manager probe

This standalone classic Mac application diagnoses a silent Speedometer disk
setup failure. It is not a benchmark and does not alter Speedometer. Build
with an existing Retro68 toolchain:

```sh
RETRO68=/path/to/toolchain tools/hfs-file-probe/build.sh
```

The source also builds with the official `ghcr.io/autc04/retro68` container,
using its default open-source Multiversal interfaces and
`RETRO68=/Retro68-build/toolchain`. No Apple SDK is needed. The allocation
operations use parameter-block traps directly (`A210`/`A010`), matching
Speedometer; Multiversal declares but does not implement the convenience
`AllocContig`/`Allocate` functions.

The output is `out/hfs-file-probe/HFSProbe.bin` (MacBinary, creator `HFPr`).
Use the normal MacBinary expander to preserve its resource fork. Launch it
inside the **same running MacBox and disk overlay** as the failing application.
A separate app Mac with a fresh overlay does not diagnose the existing disk.
Set `MACBOX_TOOLBOX` to that instance's exact toolbox socket when using
`mactool launch`. Launching from the Unix volume is fine: the probe selects
the mounted volume named `Copland System`, checks for duplicate names, and
uses its root directory explicitly.

The probe reports:

- Volume reference, driver reference, filesystem ID, attributes and free blocks.
- Read-only `PBHGetFInfo` results for root filename `` `!@#Test File ``
  (the first character is ASCII backtick, 0x60), including file lock bit,
  Finder flags, creator/type and fork sizes. It never opens, unlocks, deletes
  or changes this existing benchmark file.
- `Create`, `FSOpen`, `AllocContig` for 1 MiB, ordinary `Allocate` only if
  contiguous allocation fails (on the same file, not a fresh allocation test), `FSClose`, and `FSDelete` errors for a separate
  uniquely named `HFP-...` file. A collision is skipped; cleanup is permitted
  only after this invocation's `Create` succeeds. A failed close leaves the
  owned file in place, and cleanup failures show its path.

The full report stays in memory while the application window is open. It is
also advertised through ApplScratch, using big-endian fields:

| Mac address | Field |
| --- | --- |
| `0xA78` | Four-byte magic `HFP1` |
| `0xA7C` | Two-byte state: 1 running, 2 complete |
| `0xA7E` | Two-byte text length |
| `0xA80` | Four-byte Mac address of the report text |

Read this mailbox and the indicated text with the existing `mbpeek` or a
read-only `/proc/PID/mem` reader as administrator. The pointer is valid only
while the probe is still running. No report file is created. Close the
window with a click or key after collecting the report; the ordinary UI
redraw event is supported.

A successful allocation validates that File Manager path at that moment;
it is not a performance result. For a failed allocation, preserve the
exact operation and signed `OSErr`, the selected instance/overlay, and the
reported volume and existing-file metadata before attempting a repair.
