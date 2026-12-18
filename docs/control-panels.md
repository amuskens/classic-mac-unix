# Control panel scope

## Current behavior

The top-left Control Panels submenu puts Linux TCP/IP and Displays first.
The items under Mac OS console only open in the original console Mac.
They affect that Mac's System Folder. A MacBox with a private disk has
its own preferences. Linux TCP/IP controls host networking. Displays
sets the session default for new Mac screens. Finder's Mac Memory action
can change the next launch of an imported application.

## Proposed settings model

Make the scope explicit in each editor. Open Control Panels for system
defaults and Get Info > MacBox for an individual application. Show
“Use system setting” with the inherited value next to each override.
Reset removes the override so later changes to the default propagate.

| Setting | Owner | MacBox choice | When applied |
| --- | --- | --- | --- |
| Wi-Fi, routes, DNS, physical display, clock | Linux system | No direct hardware edits | Live where supported |
| Keyboard, mouse, sound volume | Linux desktop | Layout, speed or lower volume where the device bridge supports it | Live where supported |
| Screen depth, virtual screen dimensions | Desktop defaults | Supported values for the guest | Next launch |
| System version, ROM, extensions, RAM | Trusted environment profile | Compatible profile and bounded RAM | Next launch |
| Network, sound, clipboard, shared folders | Linux permissions | Deny or narrow the allowed access | Before granting access |
| Preferences specific to a classic extension | Guest System Folder | Private guest preferences | As required by Mac OS |

Resolve defaults, environment constraints and explicit app choices in
one launcher path shared by profile and imported apps. Validate values
before opening devices. A user override can never expand the administrator's
permissions. Give system changes an administrator check. Store personal
choices by stable application or installation identity, separate from
root-managed profiles. Do not copy passwords or host preferences into
guest disks.

Start with depth and memory. Show the effective value and its source
in Get Info. Store only explicit overrides. Include resolved boot
settings and environment identity in snapshot selection. An incompatible
snapshot needs a cold start with the correct settings. Keep the writable
disk separate from the cache and preserve it across changes. Show a
next-launch notice instead of restarting an active MacBox.

Test two apps inheriting one default, then override one, change the
default, reset the override and repeat after reboot. Verify both snapshot
and cold launches, an administrator restriction and a second user.
