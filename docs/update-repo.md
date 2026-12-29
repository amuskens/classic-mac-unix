# The update repository

Status 2026-12-29: the repository format and the host tool exist and pass
their host test (`python3 tools/update/test-repo.py`). The client on the
Mac is a separate step ([wifi-update.md](wifi-update.md) has the design of
the install into the other slot). Nothing has been published on a real
server, and no real Mac has read a repository.

A Copland update repository is a folder of static files. Any plain HTTP or
HTTPS server can serve it: nginx, Apache, Caddy, `python3 -m http.server`,
an S3 bucket, a shared host. There is no server software and no database.
The owner builds and signs the folder on the build machine and copies it to
the server. The Mac trusts nothing the server says unless the signature of
the channel index checks out against a key that was pinned in its image
when the image was built.

## Summary

- **Three kinds of unit.** A *system set* (the kernel and the Linux root
  tree, the common update), a *whole image* (rare), and *packages* (later,
  like apt). Each unit is a *manifest*, and every file of a unit is stored
  under its SHA-256.
- **Channels per machine class.** One signed index per channel: `quadra`,
  `030`, `iicx`, `duo`... Each channel names the CPU profile its builds are
  for (`portable` runs on 68030 and 68040, `quadra` only on a 68040). The
  Mac knows its channel and its profile from its image.
- **Ed25519 signatures** (RFC 8032), detached, one or more per index.
  Monocypher 4.0.2 does the arithmetic on both sides
  ([third_party/monocypher](../third_party/monocypher/README.md)).
- **Replays are refused.** Every index has a serial that only goes up. The
  Mac records the serial and the date of the last index it accepted and
  refuses an older one, even with a validly signed file.
- **Indexes expire** (default 30 days) and keys expire (default two years).
  The owner publishes again before the expiry. Keys rotate through the
  index: the current key signs an index that carries the next key.
- **No Apple software in a repository.** The ROM, the Mac OS volumes, the
  MacBox base disks and everything made from them stay on the owner's
  machines. The tool refuses to store what looks like them. An update keeps
  the copies the Mac already has.

## Layout

```
REPO/
  repo.conf                          name of the repository (informational)
  channels/
    quadra/
      index                          the signed channel index
      index.sig                      its detached signatures
      draft                          what the next index will say (unsigned)
    iicx/ ...
  objects/
    sha256/
      3f/3f6c...e1                   one file per object, named by its SHA-256
```

Objects have no file name extension, so no server compresses them on the
fly or sends them with a `Content-Encoding`. The same object serves every
channel that uses it: a system set made from one universal image and added
to `030`, `iicx` and `duo` is stored once.

`draft` is the unsigned working copy that `add-system`, `endorse` and the
other commands change; `publish` turns it into `index` and `index.sig`.
Clients never read it. It holds nothing secret.

## File formats

All text files are lines of printable ASCII ending in a newline, with no
CR and no NUL; words are separated by one space. Numbers are decimal.
Times are seconds since 1970 (UTC). Unknown lines are ignored by older
clients, so new kinds of line can be added later.

### Index

```
copland-index 1
repo copland
channel quadra
serial 1798540000
date 1798540000
expires 1801132000
profile quadra
machines q610 q800
key 4b1f...64 hex digits... 1861612000
revoke 0c3e5a1d22f0b6a4
system 1798530000 MANIFEST-SHA256 MANIFEST-SIZE
image quadra610 1798530100 MANIFEST-SHA256 MANIFEST-SIZE
package lua 5.4.8-1 MANIFEST-SHA256 MANIFEST-SIZE
```

| line | meaning |
|---|---|
| `copland-index 1` | first line, exactly |
| `channel` | the channel this index is for. The Mac refuses an index for another channel |
| `serial` | goes up with every publish. `publish` uses the larger of the last serial plus one and the current time, so it still goes up after the repository folder was lost and rebuilt |
| `date`, `expires` | when it was signed, and after when the Mac refuses it |
| `profile`, `machines` | the CPU profile of every build in the channel; the machines it is meant for (informational) |
| `key PUBKEY EXPIRES` | a key that the Mac trusts from this index on, until EXPIRES (rotation). Kept in every later index until it expires, so a Mac that skipped some indexes still learns it |
| `revoke KEYID` | a key the Mac never trusts again, pinned or not. Kept in every later index |
| `system SEQ SHA SIZE` | the newest system set: its number and its manifest |
| `image NAME SEQ SHA SIZE` | the newest whole image of that name |
| `package NAME VERSION SHA SIZE` | the newest version of a package |

`SEQ` numbers only go up as well (time-based, like the serial). The client
installs a system set only when its `SEQ` is above the one it runs. To go
back to an older build, add that build again: it gets a new, higher number.

### Signatures: `index.sig`

```
sig KEYID SIGNATURE
```

One line per key that signed. `KEYID` is the first 16 hex digits of the
public key, `SIGNATURE` the 64-byte Ed25519 signature in hex, over the
exact bytes of `index`. While keys rotate, both the old and the new key
sign. The Mac needs one valid signature from a key it trusts and that has
not expired; unknown key IDs are skipped. Only index files are ever signed
with an update key.

### Keys

`copland-repo keygen DIR NAME` writes two files:

- `NAME.sec`, mode 0600: `copland-update-secret 1` and `seed HEX`, the
  32-byte Ed25519 seed. **Never in the repository folder, never in git.**
  The tool refuses to make one inside the git tree, except under `out/`
  for test keys.
- `NAME.pub`: one line, `key PUBKEY EXPIRES NAME`. A file of such lines is
  a *keyring*; the image pins one at build time.

### Manifests

A manifest is an object. Its first line is `copland-manifest 1`.

System set:

```
copland-manifest 1
kind system
seq 1798530000
profile portable
build e692204 20261229T1200Z k1234 i5678
date 1798530000
part kernel SHA SIZE gzip RAW-SHA RAW-SIZE
part root SHA SIZE tar.gz
part files SHA SIZE gzip
```

- `kernel`: the stripped kernel ELF, gzipped for the transfer. `RAW-SHA`
  and `RAW-SIZE` are those of the file as it goes onto Linux Boot
  (uncompressed: whether Penguin loads a gzipped kernel is not known).
- `root`: the root tree as a gzipped tar (GNU format, numeric owners,
  set-user-ID bits, symlinks and hard links kept). BusyBox `tar` reads it.
- `files`: a gzipped list of every entry of the tree, one per line,
  tab-separated: type (`f`, `d`, `l`, `c`, `b`, `p`), mode (octal), uid,
  gid, size, SHA-256 (`-` for others than files), path, link target. The
  client checks what it wrote against it, and removes on update only what
  the old list had and the new one lacks.

Whole image:

```
copland-manifest 1
kind image
name quadra610
seq 1798530100
profile quadra
build ...
rootname Copland-0123456789abcdef
rootsize 402653184
part layout SHA SIZE
part boot SHA SIZE gzip RAW-SHA RAW-SIZE
part root SHA SIZE tar.gz
part files SHA SIZE gzip
local driver macos macbox
```

- `layout`: the partition map as text: `copland-layout 1`, `blocks N`,
  `drivers N`, then one tab-separated line per partition (number, type,
  name, start, blocks, source). The source is `map`, `repo boot`,
  `repo root`, or `local driver|macos|macbox|other`.
- `boot`: the whole Linux Boot HFS volume (Penguin, `vmlinux`, the rescue
  `initrd.gz`). The tool refuses one whose `initrd.gz` holds a ROM, so
  image units need a `NO_ROM=1` build.
- `root`: as for a system set, but with the slot's identity
  (`/etc/boot-cmdline`), which a new slot needs.
- `local`: the partitions the Mac must copy from its own running disk: the
  Apple SCSI driver, the Mac OS startup volume, the MacBox volume. These
  are Apple's software and are never in a repository.

Not implemented on the Mac yet: the Penguin prefs on the local Mac OS
volume name the running slot's root label, and a new slot needs its own.
The client has to rewrite them (as `scripts/penguin-setup.py` does on the
build machine) before an image unit can be installed. Until then only
system sets are installed.

Package (the format is fixed now; installing comes later, [update-packages.md](update-packages.md)):

```
copland-manifest 1
kind package
name lua
version 5.4.8-1
profile portable
depends readline
summary Lua interpreter
part payload SHA SIZE tar.gz
file usr/bin/lua
```

## Trust model

What the Mac starts with, from its image (set at build time, never from
the network; the client step adds the build option):

- a keyring of pinned public keys,
- its channel name and its CPU profile,
- the repository URL.

What it records after each accepted index, in a root-only state file
(`copland-sig accept --state`): the serial, the date, a BLAKE2b hash of
the index, and the keys and revocations indexes carried.

`copland-sig accept` accepts an index only if all of these hold:

1. It has a valid Ed25519 signature by a key that is pinned or was carried
   by an index accepted earlier, that is not revoked, and whose expiry is
   after the current time. The signature is checked first: nothing in an
   unsigned file, not even its key lines, is believed.
2. Its `channel` is the Mac's channel.
3. Its `serial` is not below the recorded one. The same serial is accepted
   only for the very same file (a re-download); a second index under one
   serial is refused.
4. Its `date` is not before the recorded date.
5. Its `expires` is after the current time.

**The clock.** A Mac's clock may read 1993 after a flat PRAM battery. The
current time used above is the later of the system clock and the recorded
date of the last accepted index, so the time never goes back below what
the Mac has already seen. A clock that is behind therefore only delays
expiry; replays are stopped by the serial whatever the clock says. A
clock that is far ahead makes every index look expired, and the Mac
refuses updates until the clock is set.

**Only then is the index read.** The shell client reads the units only
from the file `accept` passed. Every manifest is fetched by the SHA-256 the
index names, and every part by the SHA-256 the manifest names, and nothing
is written to a disk before its hash matches.

What this protects against:

- a server, mirror, proxy or network that changes files (signatures and
  hashes);
- an old, validly signed index served again to make the Mac install an
  older build (serials, dates and system numbers);
- an index for another machine class (channel and profile in the signed
  index).

What it does not protect against:

- **A stolen secret key.** Whoever has it can sign until the owner revokes
  it in an index the Mac accepts, and only then. A stolen key can also
  carry new keys of the thief's. Keep the secret key offline (on an
  encrypted volume, not on the web server), and pin a second key that is
  kept in another place, to be able to revoke the first.
- **Withholding.** A server can keep serving the last index until it
  expires, so the Mac sees no update for up to `--days` days (30 by
  default). After that the Mac reports the expiry.
- **A Mac that never saw a revocation.** A Mac that was off while a key was
  revoked and the new key carried still trusts only its pinned keys, so it
  needs an index that is signed by a pinned key, or a new image. Keep
  indexes signed by the old key and the new key together for at least one
  full expiry period when rotating.
- **Confidentiality.** Everything in the repository is public. HTTPS only
  hides what is fetched; BusyBox `wget` does not check certificates, so it
  adds no authenticity, and none is needed.

## What a system set carries

`tools/update/keep.list` names, by shell pattern, what a system set leaves
out and what the client must never replace:

| class | examples | in a system set | on the Mac at update |
|---|---|---|---|
| identity | `/etc/boot-cmdline`, `/etc/copland/card`, `/etc/copland-update/*`, `/etc/fstab` | no | kept: they belong to the slot or the card |
| state | `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/remote/*`, `/etc/bluescsi-wifi/*`, `/home/*`, `/var/lib/macbox-settings/*`, `/var/lib/copland-update/*` | no | kept, and copied to the other slot |
| local | `/etc/macbox/ROM`, `/usr/share/desktop/widgets.bin`, `/usr/share/desktop/application.rsrc`, `/etc/macbox/apps/.rsrc/*`, `/var/lib/macbox/*` (base disks, snapshots) | **never**: made from the owner's ROM or System | kept from the slot being written |
| runtime | `/var/log/*`, `/tmp/*`, `/run/*`, `lost+found` | no | left alone |
| system | everything else | yes | replaced |

On top of the list, the tool refuses any file in a system set, an image
root or a package that is named `ROM`, ends in `.rom`, or carries an HFS
or HFS+ volume signature at offset 1024. Such a file is probably Apple
software; it has to be classed `local` before the build goes on.

A system set made from a card of `make-universal.sh` serves every card of
that build, because the per-card files are identity. A system set made from
an image built with `MAC_ON_DEMAND`, `APPSET`, `PHOTOSHOP_MB` or other
`make-hda.sh` options carries the files those options changed, so a channel
should hold builds made with the options of the Macs that follow it.

## Hosting it

On the build machine, once:

```sh
# 1. Two keys, outside the git tree. Back up the .sec files.
tools/update/copland-repo keygen ~/copland-keys main
tools/update/copland-repo keygen ~/copland-keys spare
cat ~/copland-keys/main.pub ~/copland-keys/spare.pub > ~/copland-keys/pinned.keys

# 2. The repository folder and its channels
tools/update/copland-repo init ~/copland-repo --name copland
tools/update/copland-repo channel ~/copland-repo quadra --profile quadra --machines q610
tools/update/copland-repo channel ~/copland-repo iicx --profile portable --machines iicx
tools/update/copland-repo channel ~/copland-repo duo --profile portable --machines duo230
tools/update/copland-repo channel ~/copland-repo 030 --profile portable --machines se30 lc2
```

`pinned.keys` is what images are built with (the client step adds the
`make-hda.sh` and `make-universal.sh` option for it).

For every build:

```sh
scripts/build.sh
scripts/make-universal.sh --stamp 1                      # out/universal-image/card-a/HD00_512.hda
for ch in iicx duo 030; do
  tools/update/copland-repo add-system ~/copland-repo --channel $ch \
      --image out/universal-image/card-a/HD00_512.hda --kernel-config out/kernel.config
  tools/update/copland-repo publish ~/copland-repo --channel $ch --key ~/copland-keys/main.sec
done
tools/update/copland-repo check ~/copland-repo --keys ~/copland-keys/pinned.keys --deep
```

`add-system` reads the image read-only: it takes the kernel from Linux
Boot (with hfsutils) and the root tree from the ext2 partition, with no
mount and no root. `--kernel-config` makes it refuse a 68040-only kernel on
a portable channel. For the Quadra channel, use the image of the
`M68K_PROFILE=quadra` build in the same way.

Copy to the web server: objects first, the indexes last, so a client never
sees an index whose objects are not there yet:

```sh
rsync -rtv --chmod=D755,F644 --exclude 'channels/*/index' --exclude 'channels/*/index.sig' \
    ~/copland-repo/ www.example.org:/srv/www/copland/
rsync -rtv --chmod=D755,F644 ~/copland-repo/channels/ www.example.org:/srv/www/copland/channels/
```

Any server that serves the folder works. Two settings help:

- **Byte ranges** (`Range:` requests), so a broken download continues where
  it stopped (BusyBox `wget -c`). nginx, Apache and Caddy serve static
  files with ranges by default. `python3 -m http.server` does not; for a
  local test use `tools/update/serve.py`, which does.
- **Caching**: objects never change and can be cached for ever; `index`
  and `index.sig` change at every publish and should not be cached
  (`Cache-Control: no-cache`). For nginx:

```nginx
location /copland/objects/  { add_header Cache-Control "public, max-age=31536000, immutable"; }
location /copland/channels/ { add_header Cache-Control "no-cache"; }
```

Publish again before the index expires, also when nothing changed, for
example weekly from cron: `copland-repo publish ... --days 30` followed by
the second `rsync`. `copland-repo check` warns when an index expires within
a week.

Old objects stay until `copland-repo gc ~/copland-repo` removes those that
no draft and no index names (`--dry-run` first; then `rsync --delete` on
the objects folder).

### Rotating a key

```sh
tools/update/copland-repo keygen ~/copland-keys next
tools/update/copland-repo endorse ~/copland-repo --channel quadra ~/copland-keys/next.pub
tools/update/copland-repo publish ~/copland-repo --channel quadra \
    --key ~/copland-keys/main.sec --key ~/copland-keys/next.sec
# ...after every Mac has updated, and at least one expiry period later:
tools/update/copland-repo revoke ~/copland-repo --channel quadra KEYID-OF-MAIN
tools/update/copland-repo publish ~/copland-repo --channel quadra --key ~/copland-keys/next.sec
```

New images pin the new key. A key that was stolen is revoked at once with
an index signed by a key the Macs still trust (the spare).

## What was tested

Host only, on macOS (`python3 tools/update/test-repo.py`, about three
minutes):

- Monocypher's Ed25519 against the three RFC 8032 test vectors, and the
  same signature from OpenSSL 3.5 for a key that `copland-sig` made;
- a repository made from a synthetic image (an Apple partition map with a
  zero-filled driver partition, an empty HFS "MacOS", a Linux Boot with a
  made-up kernel and an ext2 root of made-up files built by `mke2fs -d`):
  the system set carries the system files with their set-user-ID bit,
  symlinks, hard links and a sparse file, and leaves out every identity,
  state, local and runtime file; a file with an HFS signature outside the
  local class stops the build;
- `accept`: a fresh index, the same one again, a newer one; refused: an
  older one (replay), one for another channel, a changed one, an expired
  one, one signed by an unknown key, one signed by an expired key, a second
  index under one serial; accepted with the clock in 1993, after which a
  replay is still refused; a key carried by one index, an index signed by
  that key alone, a revocation of the old key, after which the old key's
  signature is refused;
- `check` finds a damaged object; packages and image units are stored and
  checked; a package may not install a kept file; an image whose rescue
  initramfs holds a ROM is refused.

Not tested: a real web server, a real Mac, the speed of `copland-sig
accept` on a 68030 (one Ed25519 check over an index of a few kilobytes),
a full-size image made by `make-hda.sh` (the build machine of this change
had no driver template, so the test uses a synthetic image), and the
whole-image install.
