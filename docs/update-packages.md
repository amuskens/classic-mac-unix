# Packages from the update repository (design)

Design, 2026-12-29. **Nothing here is implemented on the Mac.** The
repository side already stores packages ([update-repo.md](update-repo.md),
`copland-repo add-package`); this page designs the client, a small apt for
Copland: install, remove and upgrade single programs with their
dependencies, from the same signed channel index that carries the system
set.

## Why not apt or opkg itself

- Copland has no Debian base: a BusyBox root, static binaries, no dpkg
  database and no shared glibc ([linux-apps.md](linux-apps.md), "Debian
  Ports and APT"). Unpacking Debian packages over it can replace system
  files.
- apt needs tens of MB of RAM to resolve dependencies; the target is a
  16 MB Mac with about 5 MB free.
- opkg is smaller, but its feeds are signed with `usign` or GPG and keyed to
  a different trust store; Copland already has one (pinned Ed25519 keys,
  serials, expiry). Two trust stores would be two things to get right.

So the client is BusyBox `sh` and `awk` over the index the system updater
already accepts, and the package payloads are tar files like the root tree.

## What a package is

The manifest (already produced by `add-package`):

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

- **Files only below `/usr/local` or `/opt/NAME`** for packages that come
  later. `add-package` today refuses only kept files; it should also refuse
  any path that the system set has (so a package can never replace a system
  file, and a system update can never overwrite a package). Proposed rule:
  packages install under `usr/local/` (binaries in `usr/local/bin`), and
  the system set never ships anything there.
- **`depends`**: names of other packages, no version constraints in the
  first version. A channel carries one version of each package (the
  newest), as the index already does, so "the version in the channel" is
  the only one there is.
- **Optional lines to add later**: `conflicts NAME`, `provides NAME`,
  `needs-system SEQ` (the lowest system set the package runs on),
  `size-installed BYTES`, `postinst` (refused in the first version: no
  scripts run as root from a package).
- **Profile**: a package carries the profile of its channel; a `quadra`
  package never reaches a 68030.

## Where state lives

```
/var/lib/copland-update/packages/NAME/manifest   the manifest it was installed from
/var/lib/copland-update/packages/NAME/files      what it put on the disk, with SHA-256
/var/lib/copland-update/packages/NAME/auto       present if only installed as a dependency
```

`/var/lib/copland-update/*` is in the *state* class: a system update keeps
it, and the copy to the other slot should copy `packages/` and the files
under `/usr/local` with it (to add to the machine-state copy of
`copland-update install`).

## Commands

| command | what it does |
|---|---|
| `copland-update search [WORD]` | packages in the accepted index, with summary and installed version |
| `copland-update add NAME...` | resolves dependencies, downloads, checks, installs |
| `copland-update remove NAME...` | removes them, and packages that were only there for them (`auto`) and are no longer needed |
| `copland-update upgrade` | the system set as today, and every installed package whose version in the index differs |
| `copland-update list` | installed packages |

All are root only, like the rest of `copland-update`. A user-level
`copland-app` stays for the build's own bundled apps.

## Resolving dependencies

The index is a flat list; resolving is a closure over `depends`:

1. Start with the names asked for. Look up each one's manifest (fetch by
   hash, check the SHA-256). Add every name in `depends` that is not
   installed. Repeat until nothing is added.
2. A name that is not in the index stops the whole install, before
   anything is downloaded.
3. Order: dependencies first (a depth-first walk; a cycle is refused).

With one version per package and no version constraints this needs no
solver: awk over at most a few hundred lines, a few KB of memory.

## Installing one package

1. Download the payload with resume (the same `fetch` as the system set)
   into the staging folder; check SHA-256 and size.
2. List the tar and refuse it if any path is absolute, has `..`, lies
   outside the package's allowed folders, or is already owned by another
   package or by the system set (`/var/lib/copland-update/files`).
3. Unpack into a temporary folder on the same filesystem, then rename each
   file into place; record `packages/NAME/files` only after every rename.
   A power cut leaves either the old state or a complete package, plus
   temporary files that the next run removes.
4. Remove: delete exactly the files in `packages/NAME/files` whose SHA-256
   still matches (a file the user changed is kept and reported), then the
   empty folders, then the record.

## Trust

Nothing new: a package is reachable only through a manifest whose hash is
in a channel index that `copland-sig accept` accepted. Replays are already
stopped by the index serial. One addition is needed so that an attacker
cannot serve an older index *within* its validity to roll a package back:
`upgrade` installs only a version that differs from the installed one
*and* comes from an index whose serial is above the one the installed
package came from (record the serial in `packages/NAME/manifest`'s
directory as `serial`).

## Open questions for the owner

1. Is `/usr/local` (and `/opt`) acceptable as the only place packages go?
2. Should packages follow the system set to the other slot, or stay per
   slot like `/home`?
3. Is "one version per channel, no version constraints" enough, or are
   pinned versions wanted?
4. Which programs first: the build's own Linux apps (Git, Python, Lua,
   Mutt) moved from `copland-app` into packages?
5. A Desktop control panel ("Software Update") for check, install and
   commit, with doas, later?
