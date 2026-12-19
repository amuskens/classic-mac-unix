# Copland 68k application survey

This is a fixed sample of 100 distinct classic applications from the
[Macintosh Garden public repository](https://macintoshgarden.org/forum/public-access-file-repository).
The sample favours small, self-contained utilities, editors, graphics,
science and network clients. It includes fat applications and one dedicated
installer. It cannot predict compatibility across the whole Garden.

## Run

From the repository root on macOS, use Python 3.10+, unar, QEMU with q800
support, qemu-img and sips. Build Copland with `scripts/build.sh` and prepare
the [System 7.5.3 disks](../../docs/system753.md) for the VM steps. Listing and
fetching need only Python and the adjacent CSV manifest.

```sh
python3 tools/garden/garden.py list
python3 tools/garden/garden.py fetch
python3 tools/garden/garden.py test --jobs 2
python3 tools/garden/garden.py exercise --jobs 2
python3 tools/garden/garden.py summary
```

Append numbers to select specific apps, for example
`python3 tools/garden/garden.py test 6 13 36`. Use the software according
to its terms. No application, ROM, license key or System disk is distributed.
The script uses one public FTP session, checks sizes and SHA-256 against
the surveyed archives, and reuses matching files in `out/garden/files`.
Checksums identify the tested bytes and do not establish publisher authenticity.
If the mirror changes a file, check it independently before changing the manifest.

The harness extracts archives on the host with unar. It checks the chosen
APPL for CODE 0 and a nonzero segment. It stages the package including data
files, resource forks and Finder metadata in a fresh guest under
`~/Mac/Applications/Test`. It normalizes filenames to a restricted ASCII
subset and 31 characters. Renaming a companion file can affect an app.
The initial sweep used AppleDouble metadata. A follow-up added native macOS
FinderInfo for data-only files after Anagrams failed to find its dictionaries.
That fix is included in the script.

Each run boots an isolated q800 with 128 MiB of Linux RAM, 800×600 indexed
8-bit video, restricted QEMU networking and fresh qcow2 overlays. It calls
Finder's `desk-import app` as the desktop user. The shared console Mac is
not started. These are private MacBox cold launches. The test stops the
disposable VM after capturing the screens and logs. It does not exercise
shutdown, the native archive expander or long-term persistence.

## Read the results

[results.csv](results.csv) contains the reviewed findings for Copland
`7a864b2`. The initial sweep recorded two screenshots per application and
a final desktop process report. The later screenshot was normally taken
about six seconds after observing the launch event, with extra time for
the pilot and some retries. All 100 launch events reached Finder. This
alone does not demonstrate a working application.

| Outcome | Count | Evidence |
| --- | ---: | --- |
| action | 20 | A specific interaction or computation produced the observed result |
| ui | 32 | An app interface, document or task dialog appeared |
| prompt | 17 | Only a startup, registration or other preliminary screen confirmed |
| warning | 11 | A limitation or dependency warning appeared |
| blocked | 10 | Startup or use blocked by an error, dependency or account requirement |
| unclear | 3 | Insufficient evidence beyond menus or an ambiguous panel |
| installer | 1 | File Buddy completed installation but required a catalog rescan |
| error | 3 | Mac OS system error in the guest |
| crash | 2 | MacBox SIGSEGV in Mac code |
| forcequit | 1 | Force Quit alert without a confirmed process crash |

The outcomes include follow-up checks. They do not certify every feature.
In particular the network was restricted, no remote service was tested,
and no printer, microphone, CD or floppy was attached. Physical 68030 and
68040 systems were not tested.

Each `test` run writes `out/garden/NNN/{early.png,late.png,result.log,serial.log}`.
The generated `observations.csv` records technical signals only. Inspect
the screenshots for dialogs and crash alerts. Exit status zero means the
harness captured evidence. It does not mean every app worked. Re-running
a selected ID replaces its disposable artifacts. Run `summary` to rebuild
the full observations table.

The optional `exercise` step sends fixed input in separate guests for BBEdit
Lite, Chipmunk BASIC, ClipsPad, iCalc, Calculator II and Edit II. Inspect
`out/garden/probe-NNN/after.png` for text, 123 or 5. Other follow-ups in
the reviewed report, including File Buddy installation and license dialogs,
were supervised separately. The script does not agree to terms or register
software.

## Launch regression checks

Run `python3 tools/garden/garden.py check` to repeat the two crash cases
(082 and 083) on the current build. Explicit numbers select other apps.
Unlike `test`, this exits nonzero on a MacBox signal, a system error box,
a missing Finder launch event, or a missing client or window under the
staged application name at the final sample. Apps that rename their
window or quit normally may fail this check. Review the screenshots for
startup dialogs. The check covers only the launch interval.

The `requirement` column in observations.csv records messages from the
Linux Toolbox agent. To exercise the checks, rebuild the Linux userland
and install the rebuilt Linux Toolbox on the test disks before running
`python3 tools/garden/garden.py test 15 18 38 70 72`. On a System 7.5.3
guest without either extension, expect the following results.

| Survey IDs | Expected behaviour |
| --- | --- |
| 015, 018 | Coaster needs Appearance Manager 1.0.1 and CronoTask needs Appearance Manager. Both also accept Mac OS 8. |
| 038, 070 | ImageViewer and ScreenMovie stop before the Finder event and report that QuickTime is required. |
| 072 | SoundApp logs a warning about optional QuickTime features and proceeds to Finder. |

These rules apply to `mactool launch` and match the surveyed APPL creator
and resource fork length. This is a heuristic. Other builds, aliases,
and launches made directly inside the Mac may bypass it. The agent checks
the running guest with Gestalt. An inconclusive probe leaves the decision
to the app. A positive QuickTime probe does not verify individual codecs.
The checks do not install extensions or change the historical results.

## Compare a different Finder disk

Use a separate result directory to keep the original screenshots and
reuse the verified archive cache. Prepare the [compatibility disk](../../docs/system753.md#private-application-compatibility)
and rebuild Copland first. An alternate initramfs can be supplied with
`--initrd PATH`.

```sh
python3 tools/garden/garden.py test 5 15 18 32 34 38 41 47 58 62 67 70 72 74 75 82 83 91 \
  --finder-disk out/finder-classic.dsk --output out/garden-classic
python3 tools/garden/installer_test.py --finder-disk out/finder-classic.dsk
```

The installer test runs File Buddy 5.3.8 Easy Install in an isolated
overlay, chooses Quit and checks the launcher and icon after shutdown.
It does not reopen the Mac to trigger a second scan. A system error alert
is itself a visible surface. Check the error column and screenshots even
when a window is present.

Explicitly selecting `exercise 5 74` also tests the Recording Settings OK
button and T-Minus Ten's Install button on the classic profile. The latter
installs the bundled extension only in the disposable guest. Review
`probe-005/after.png` and `probe-074/after.png`. Neither click runs in
the default exercise set. The test guest has no host microphone bridge.
