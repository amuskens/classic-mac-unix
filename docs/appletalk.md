# AppleTalk printing: "Linux Printer" in the Chooser

Part D of the [printing specification](printing-spec.md) (section 3.5).
The Mac's own LaserWriter 8 driver finds **Linux Printer** in the Chooser,
sets it up with Auto Setup, and prints to it. The PostScript goes to the
Linux print service, `macprintd`, as a kind 2 (PostScript) job, and from
there to the printer chosen in the Printers control panel. Nothing new is
installed on the Mac apart from Apple's own AppleTalk and printing files.

```
 Mac (macbox)                         Linux
 LaserWriter 8 ──EtherTalk──► macbox ──► atmacN tap ──► macpapd ──► macprintd
 MacTCP        ──IP─────────► macbox ──► slirp (as before)          /run/macprint/socket
```

## The link: one private tap per macbox

slirp carries only IP and ARP, so macbox now splits the Mac's Ethernet
traffic (`macbox/basilisk/atalk_frame.h`, used in
`third_party/basilisk/src/Unix/ether_unix.cpp`):

- EtherTalk Phase 2 frames, that is 802.3 frames with a SNAP header for
  DDP (`AA AA 03 08 00 07 80 9B`) or AARP (`AA AA 03 00 00 00 80 F3`),
  go to a tap device of this macbox, **atmacN**;
- everything else goes to slirp, as before;
- from the tap, only well-formed EtherTalk frames come back to the Mac.
  They pass the same receive gate as slirp's frames.

macbox makes the tap itself (`NetMacboxPrepare` in
`macbox/basilisk/net_macbox.cpp`), as root, in `MacboxSandboxInit` after
the Terminal helper is forked and before Landlock and seccomp. After that
it only reads and writes the descriptor. The tap:

- is not persistent: it goes away when macbox ends (and comes back when the
  supervisor starts macbox again);
- belongs to the Mac's user (`TUNSETOWNER`, `TUNSETGROUP`), which is how
  macpapd knows whose print jobs these are;
- is up with `IFF_NOARP` and `rp_filter=1`, has no IP address and no
  AppleTalk address, and is never bridged to a real interface. Every IP
  packet that Mac code might write into it is dropped by the reverse-path
  filter, and the kernel's own AppleTalk ignores it (no address on it);
- is made only when `ether slirp` is in the prefs, `noappletalk` is not,
  and macbox runs as root (as the console Mac does). Otherwise macbox says
  `no AppleTalk link` in its log and runs as before.

**Why one tap per macbox, and not one shared segment.** Each Mac already
gets a private slirp NAT. Macs restored from the same snapshot also share
their AppleTalk node address (it is cached in the snapshot's memory and
PRAM), so on one shared segment they would collide, and one Mac could see
and talk to the other. A private link per Mac avoids both, and it also
means the Mac can never reach a real AppleTalk network through Linux.

`MACBOX_NET_TRACE=1` (kernel command line or environment) decodes DDP
(addresses, type, ATP request/response/release with the PAP function) and
AARP in `/var/log/macbox.log`. The `SIGUSR2` sampler line gains
`appletalk: tx N rx N dropped N`.

## The Linux side: macpapd

`appletalk/macpapd.c` and `appletalk/at.c` (the protocol core, tested on
the host). It is a small AppleTalk node in user space, not netatalk:

- **Why not netatalk.** netatalk's `atalkd` and `papd` use the kernel's
  AppleTalk (`AF_APPLETALK`). The kernel gives one address per interface
  and routes between them, so N private links would need N networks, a
  router configuration per Mac that appears and disappears, and a router
  that would forward between the Macs. macpapd talks raw EtherTalk on each
  tap through an `AF_PACKET` socket instead, with the same fixed address
  on every link, and nothing is forwarded between links. It is 82,864
  bytes, static (musl, m68k, stripped); netatalk 2.2 would add a few
  hundred KB plus Berkeley DB and libgcrypt for the parts we do not need.
  netatalk 2.2.6's `papd` was read as a reference for the LaserWriter 8
  query answers and the PAP session (see "Credits").
- `CONFIG_ATALK` stays on: the desktop's AppleShare client
  (`desktop/src/afp.c`) uses it on `eth0`. macpapd does not use it.

What it does on each `atmac*` link:

| Protocol | What macpapd does |
| --- | --- |
| AARP | Answers requests and probes for its own address, **ff00.253** (net 65280, node 253), from the Ethernet address `02:00:41:54:00:fd`, which is never the tap's own: frames to it are `PACKET_OTHERHOST` for the kernel. |
| (routing) | None. There is no router on the link, so the Mac stays in the start-up range (`ff00`-`fffe`) and macpapd never claims to be a router for it. (AppleBridge learned that a seed router for the start-up range breaks classic Macs; see "Credits".) |
| NBP | Answers `LkUp` and `BrRq` for `NAME:LaserWriter@*` with one entry per printer, printer *i* on DDP socket 0x80+*i*. Wildcards `=` and `≈` work as in the Chooser. |
| ATP | Requests, responses with exactly-once (XO) caching, TRel and its timer codes; retries its own requests every 5 s. |
| PAP | OpenConn (flow quantum 8, 512-byte packets), SendData both ways, Tickle, CloseConn, SendStatus (`status: idle` or `status: busy`). Up to 4 connections per link; the fifth Mac gets "busy". A connection that is silent for 120 s is dropped. Several jobs run one after another on one connection, as LaserWriter 8 does in Auto Setup. |

**Printers.** From `/etc/macprint/printers.conf`, the `appletalk NAME
PRINTER` lines (section 3.2 of the spec): NAME is published, its jobs go
to PRINTER. Without any `appletalk` line, macpapd publishes
**Linux Printer** for the default network printer (empty printer name in
the `JOB ` packet). macpapd watches the file with inotify (or its folder,
until the folder exists) and reloads it on `SIGHUP`. Names are up to 32
bytes; at most 8 printers.

**LaserWriter 8's questions.** A job that starts with
`%!PS-Adobe-3.0 Query` is answered, not printed. macpapd says it is a
LaserWriter 16/600 PS (PostScript level 2, version 2014.106, the 35
standard fonts, Type 42, 600 dpi, 8 MB, no cassette or envelope feeder),
the values of that printer's PPD, so Auto Setup picks that PPD when it is
installed. Feature queries it does not know get the default named in the
query's own `%%?End...: DEFAULT` line, as netatalk's `papd` does.

**Print jobs.** macpapd reads the DSC header for the title
(`%%Title`), the application (`%%Creator`, without LaserWriter 8's
": LaserWriter 8 8.3.4" suffix) and the paper (`%%DocumentMedia`, else
A4 when `%%BoundingBox` is taller than Letter), connects to
`/run/macprint/socket` **as the Mac's user** (`setegid`/`seteuid` to the
tap's owner around `connect`, so `SO_PEERCRED` gives that user), and sends
`JOB ` (kind 2), the PostScript unchanged in `DATA` packets of 32 KB,
and `END `. If macprintd says `ERR ` (or is not running), the Mac gets a
PostScript error, `%%[ Error: MESSAGE; OffendingCommand: spooler ]%%`,
which LaserWriter 8 shows in its status window. A job cut short (the Mac
closes or goes silent) is sent `ABRT`.

**Privileges.** macpapd starts as root from `S46appletalk`, becomes
`nobody`, sets `no_new_privs` and splits into two processes. The one that
parses the Macs' frames keeps only `CAP_NET_RAW` (packet sockets). A small
broker keeps only `CAP_SETUID` and `CAP_SETGID`: for each job it is given
a tap's name, reads the tap's owner from sysfs, connects to macprintd as
that user and passes the socket back. Frames come from code running in a
Mac, so a bug in the parser can at most submit jobs as a user whose Mac
is running, never become root or another uid. A tap without an owner, or
owned by root, gets no print jobs. New and vanished taps are seen
through netlink link events; a tap that macpapd bound to while it was
still down works once macbox brings it up.

Debugging: `macpapd -v` logs connections and jobs; `-v -v` every ATP
packet with its PAP bytes and the start of its data, `-v -v -v` all of
the data (the queries LaserWriter 8 sends, and the answers).

## Setting up the Mac

The Mac needs classic AppleTalk on Ethernet, the Chooser and LaserWriter 8.
`tools/appmacs/appletalk753.sh DISK EASY PRINTING` copies them into a
staging copy of a System 7.5.3 disk from your own Apple disks (nothing is
downloaded):

- from EASY (the Easy Install donor, `out/install753/extras.dsk`):
  Extensions:EtherTalk Phase 2, Control Panels:Network, and Apple Menu
  Items:Chooser when the disk has none;
- from PRINTING (a disk with Apple's printing software, such as
  `images/system753.dsk`): Extensions:LaserWriter 8, PrintMonitor and
  Printer Descriptions:LaserWriter 16/600 PS.

Then, on the Mac:

1. **Apple menu → Chooser → AppleTalk: Active** (on a fresh Mac it says
   "Active on restart"), and **Special → Restart**. This is PRAM byte
   `0x13` (`SPConfig`): its low nibble goes from 2 (port B for serial) to
   1 (AppleTalk), so `/var/lib/macbox/main/USER/xpram` byte 19 becomes
   `0x21`. Tests can write that byte before macbox starts.
2. With EtherTalk Phase 2 as the only AppleTalk link, the Mac uses
   Ethernet without further choice; the Network control panel shows it.
3. **Chooser → LaserWriter 8 → Linux Printer → Setup** (Auto Setup). The
   PPD "LaserWriter 16/600 PS" is chosen and its options are filled in.
4. Print. Background printing (PrintMonitor) works; so does printing with
   it off.

## Tests

- **Host**, `make -C appletalk test` (also run by the build): a fake Mac
  against the protocol core under AddressSanitizer and UBSan. Frames and
  checksums, NBP matching, query answers, AARP and NBP, a query job, Auto
  Setup's two query jobs on one connection, a 9000-byte print job with a
  lost response packet and its retry, a refused job (PostScript error to
  the Mac), timeouts, "busy". 173 checks pass (clang on macOS, gcc in the
  build container).
- **Frame filter**, `tools/nettest/atalkframe-test.c`: the macbox frame
  classifier on good, truncated and lying frames and 2 million random
  frames under ASan. 16 checks pass.
- **Real tap**, `tools/nettest/appletalk-tap-test.sh` (build container,
  `--cap-add NET_ADMIN --device /dev/net/tun`): macpapd on a tap made the
  way macbox makes it, a fake Mac in Python and a fake macprintd. AARP,
  NBP for two printers, status, a query, a 26 KB print job that arrives
  unchanged with `SO_PEERCRED` uid 1000, the parser as `nobody` with only
  `CAP_NET_RAW` and the broker with only `CAP_SETUID` and `CAP_SETGID`, the
  link going away, and a tap that comes back down and is brought up later.
  15 of 15 pass.
- **QEMU** (Quadra 800, 128 MB, 7.5.3 Finder disk prepared with
  `appletalk753.sh`): the Mac's AARP probes and NBP lookups arrive on
  `atmac0`; after AppleTalk was made active and the Mac restarted, the
  Chooser lists **Linux Printer** under LaserWriter 8; Auto Setup sends
  two query jobs on one connection, macpapd answers them, and LaserWriter
  8 picks the LaserWriter 16/600 PS PPD with 8 MB, no cassette, no
  envelope feeder; SimpleText prints a page with background printing on.
  A stand-in for macprintd (a small listener on its socket; macprintd
  had not landed yet) received `JOB ` kind 2 from the Mac's user (uid
  501), title "untitled", page 612 x 792, and 14,812 bytes of LaserWriter
  8 PostScript with the document's text, about 1 s from OpenConn to `OK`
  (QEMU on an Apple Silicon host: not a real-Mac timing).
- **QEMU with the real macprintd** (main with PR #53): `printers.conf` with
  `printer Laser socket 127.0.0.1:9100`, `default Laser` and
  `appletalk "Office LaserWriter" Laser`, and `nc -l -p 9100` as the
  printer. macpapd picked the new file up by itself; the Chooser listed
  **Office LaserWriter**; Auto Setup worked; SimpleText's job went
  Mac → macpapd → macprintd ("job 1 done: sent to Laser") → the listener,
  14,560 bytes with the document's text. Pointing the `appletalk` line at
  the PDF printer made macprintd refuse the job, and the Mac got the
  PostScript error (see "Known limits").
- Screenshots, the PostScript and a summary are in `out/appletalk-qemu/`
  (not in git).
- **Not tested**: a real Mac (LC II, IIcx, Quadra 610) and its speed, a
  real printer behind macprintd, Open Transport's AppleTalk, and more than
  one Mac at a time on real hardware.

## Known limits

- **A refused job looks printed on the Mac.** When macprintd refuses a job
  (no network printer, a printer that cannot take PostScript), macpapd
  sends `%%[ Error: MESSAGE; OffendingCommand: spooler ]%%` with its end
  of file, and logs the refusal in `/var/log/macpapd.log` (macprintd in
  `/var/log/macprint.log`). LaserWriter 8 8.3.4 receives the message but
  shows nothing, with background printing on or off: macprintd answers
  only at `END `, after the Mac has sent the whole job, when a real
  printer would have reported the error while the job was still running.
  A fix needs macprintd to answer a bad `JOB ` at once, or a notice on the
  Linux side.
- One job at a time per connection; up to 4 connections per Mac.
- Printer status is `idle` or `busy` only; the queue of macprintd is not
  reflected in the Chooser.
- The Mac learns its AppleTalk address at start-up. A Mac resumed from a
  snapshot keeps the one it had, which is fine on its private link.
- Only EtherTalk Phase 2 (SNAP). Phase 1 (Ethernet II type 0x809B) frames
  are not forwarded.

## Credits

The start-up range lesson (no seed router on a private link for classic
Macs) and the idea of checking an AppleTalk link configuration with a
script come from **AppleBridge** by Pit Förster (MIT licence), decisions
D-018 to D-024 and `check_atalkd_conf.py`. No AppleBridge code is used.
netatalk 2.2.6 (GPL) was read, not copied, for the PAP session and the
LaserWriter 8 query answers.
