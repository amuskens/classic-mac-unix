# MacBox settings

Use the top-left menu > Control Panels > MacBox to set memory and color
depth for new application Macs. Administrators can save system defaults.
Displays edits the same depth. Linux TCP/IP controls host networking.
Mac OS panels change only the console Mac's System Folder.

Select an application in Linux Finder and choose File > MacBox Settings
or Get Info > MacBox. Each setting can inherit its default independently.
Use Defaults resets both and selects Private MacBox. Save and relaunch.
Running Macs keep their settings. Settings live in `/var/lib/macbox-settings`
by user and profile or installation. They persist on a writable Linux
disk. A disposable QEMU overlay loses changes when discarded.

## Sharing the main Mac

Choose **Use main Mac** for a trusted application in the Unix share or
an application profile whose startup name identifies a unique app on the
console disk outside the System Folder. The desktop starts or selects
Mac OS and sends the request to its Finder. This requires a current Linux
Toolbox in Startup Items. To prepare a fresh copy, run
`scripts/install-mac-apps.sh --copy out/console-with-tools.dsk`.

Shared apps appear inside the Mac OS window and share RAM, extensions,
files and crashes. Their private settings take effect again when switched
back. Quit individual apps normally. Shut down the main Mac to reclaim its
memory. Installers and shortcuts to private disks need their own Mac.
Direct `macbox-app` invocations always request a private launch.

## Automatic memory

Linux-visible RAM is rounded down to whole MiB. Up to 24 MiB, the desktop
defers console startup unless booted with `showmac`, gives the console
4 MB and defaults to 8-bit color. Automatic application RAM caps are 4 MB
through 24 MiB, 6 through 40, 8 through 64 and 16 through 128. Larger
machines use profile RAM or 48 MB for imports. Explicit settings override
automatic sizing. Leave room for Linux, video buffers and the app.

## Component sets

Build a frozen disk from your own System 7.5.3 image on a host with hfsutils.

```sh
tools/appmacs/mkappdisk.sh --set minimal images/system753.dsk out/tiny.dsk ':Apple Extras:SimpleText'
```

In the root-owned SimpleText profile, point `disk` at the installed copy
of that image, add `#@set minimal` and set `ramsize 2` for the experimental
2 MB configuration. Only minimal profiles allow 2 or 3 MB in Get Info.
This budget includes the application. Test a real workload before relying
on it. Other profiles and the system-wide setting start at 4 MB.

The default `full` keeps the source configuration. On the supplied disk
`minimal` moves active extensions, control panels and startup items into
disabled folders. `network` retains MacTCP, and `printing` retains ImageWriter.
Use the corresponding `#@set` tag and disk in each profile. These sets
do not configure Linux connectivity or printer hardware. Each app, user,
depth, RAM size and set has its own desktop snapshot, built on first use.
Apps can share a frozen base disk. Independent processes still use separate
guest RAM. Use `macbox-app --forget APP` when replacing the underlying image.

After building Linux, run `tools/appmacs/run-low-memory-test.sh` for
a 20 MB QEMU test with a disk-backed root, minimal SimpleText snapshot,
shared Finder launch and document reopen. Screenshots are in
`out/low-private` and `out/low-shared`.

## Future scope

| Setting | Owner | MacBox choice | When applied |
| --- | --- | --- | --- |
| Wi-Fi, routes, DNS, physical display, clock | Linux system | No direct hardware edits | Live where supported |
| Keyboard, mouse, sound volume | Linux desktop | Layout, speed or lower volume where the device bridge supports it | Live where supported |
| Screen depth, virtual screen dimensions | Desktop defaults | Supported values for the guest | Next launch |
| System version, ROM, extensions, RAM | Trusted environment profile | Compatible profile and bounded RAM | Next launch |
| Network, sound, clipboard, shared folders | Linux permissions | Deny or narrow the allowed access | Before granting access |
| Preferences specific to a classic extension | Guest System Folder | Private guest preferences | As required by Mac OS |
