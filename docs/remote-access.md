# Quadra remote testing

Remote Access is optional. Only build it into a private test disk. A key
holder gets a shell as the desktop user `mac`, including that account's
existing administrator permissions and access to user files. Keep the
private key on the testing computer.

## Build a test disk

Build the usual kernel and desktop with `scripts/build.sh`. Build the static
server separately with `scripts/build-remote.sh`. Add
`REMOTE_KEY="$HOME/.ssh/copland_quadra_test.pub"` to the environment of
the normal `scripts/make-hda.sh` invocation. Supply one Ed25519 public key.
The disk builder includes Dropbear, the public key and the initial access
settings only when REMOTE_KEY is set. The test image starts with all
three controls on. Leave REMOTE_KEY unset for ordinary images.

The desktop starts Dropbear for the original mac session on a trusted
boot. If the desktop does not, `remote-ssh-watch` does (below, "When desk
is not running"). The first boot generates a host key on the writable system disk.
Keep booted disks private. Cloning a booted disk copies its host identity.
Dropbear accepts public keys only, denies root login and restricts logins
to the quadra-remote group. The public key file is root-managed. Host
key generation can take time on a real 68k machine.

## When desk is not running

SSH does not depend on the desktop. `/etc/init.d/S50remote` starts
`remote-ssh-watch` on a disk built with Remote Access (it exits at once on
other disks). Every 10 seconds the watch checks three things. Is SSH
wanted? Is anything listening on port 22? Is desk running? If SSH is
wanted and nothing has listened for two checks in a row, it starts the
same server through `desk-ssh` with its own pid file
(`/run/remote-ssh.pid`):

- desk did not start (no session user, an untrusted command line, a broken
  binary, no `desktop` on the command line), crashed or exited: SSH is up
  within about 20 seconds of S50remote, or of the server going away.
- desk runs but has not started SSH 240 seconds after boot (a desk that
  hangs on the way up, or desk's server exited on its own): the watch
  starts it then. Remote Access then says "SSH stopped. The backup server
  takes over."

Whether SSH is wanted follows desk:

- While desk runs, the watch follows the mode desk wants, which desk
  writes to `/run/desk/remote-mode` when it starts and whenever a switch
  in Remote Access changes. That is 0 when desk keeps SSH off: a session
  user other than `mac` (uid 501), an untrusted boot, no key. A switch
  turned off holds even when `/etc/remote/mode` could not be written
  ("Change applies until restart only").
- Without desk, desk's own rule: Dropbear, `authorized_keys`, mode 1, 3
  or 7 in `/etc/remote/mode`, and `/etc/autologin` naming `mac` or
  nobody. A disk whose session user is someone else gets no SSH from the
  watch.

desk stays in charge while it runs. Whenever desk starts its own server
(`desk-ssh` with no argument), it takes the host key lock and then stops
the watch's server (`remote-ssh-watch yield`), so desk's takes port 22
even when the watch's was still making the key. The watch never stops
desk's server: the fallback writes its own pid to its pid file before
anything else, and the watch stops only that pid while it is still that
`desk-ssh` or `dropbear`. When the switch in Remote Access is turned
off, the watch stops its own server within 10 seconds. Open sessions
stay, as they do when desk stops its server. Without desk, write the mode
by hand: `echo 0 | doas tee /etc/remote/mode`. If three starts in a row
never listen, the watch tries only every 5 minutes.

### Cost

While desk runs and its own server listens on port 22, the watch does
no periodic work. It parks in one `sleep` of up to 10 minutes. desk
wakes it when its server exits and whenever it writes a new mode, and
`S49desktop` wakes it when desk exits (`remote-ssh-watch wake`). A wake
leaves `/run/remote-ssh-watch.wake` and stops the watch's own `sleep`
(its pid is in `/run/remote-ssh-watch.nap`), never a signal to the
watch itself: after a trapped signal, BusyBox 1.38 ash's `read` builtin
spins. The watch then checks at once and goes back to every 10
seconds, so it takes over as quickly as before. Its checks use shell
builtins only, with no `pidof`, `stat`, `grep` or `$(...)` subshell:
it finds desk through `/proc/PID/comm` (owned by root) and port 22 by
reading `/proc/net/tcp` line by line. Do not use `read -t` as a sleep
in it: on this BusyBox it wakes about 8 times a second.

On a 16 MB SE/30 (the Snow model, branch `perf/snow-bench`) the old watch
took about 1.4 s of processor time per 10 s check, mostly fork, exec
and exit under memory pressure. That halved Speedometer's CPU score in
a Mac (0.026 to 0.014 with the window visible). `REMOTE_SSH_PARK=0` in
the watch's environment or the file `/etc/remote/no-park` makes it
check every 10 seconds throughout, as before (with the cheaper
checks). The log says "parked" when it parks.

The watch also starts SSH on an untrusted boot (`/run/cmdline-untrusted`,
docs/accounts.md, "Boot volume"), where desk does not run at all. The
tripwire withholds what the person at the machine could use: automatic
login, `rootshell` and the Mac. SSH gives nothing to that person. It
admits only the holder of the test key, and that is how the owner can
look at the boot and run `doas boot-cmdline accept` from away. On
21 Dec 2026 a kernel swap left the Quadra's `/etc/boot-cmdline` one
switch longer than its command line. desk did not start, so neither did
SSH, and the machine stayed unreachable until someone was at it.

`doas remote-ssh-watch status` shows the watch's server, port 22 and the
mode. The log is `/run/remote-ssh.log`. The shutdown script stops the
watch first, waits for it to go, then stops its server and waits for a
host key being written (`remote-ssh-watch stop`).

## Connect

Find the IPv4 address in **Control Panels > Network**. Substitute it for
HOST below. On first connection verify the SSH fingerprint against the
output of `ssh-keygen -lf` on a trusted copy of the Quadra's
`/etc/remote/hostkey.pub`. A rebuilt disk generates a new host key.
If you gave the account another user name at the first start, use it in
place of `mac`.

```sh
ssh -i ~/.ssh/copland_quadra_test -o IdentitiesOnly=yes mac@HOST 'deskstat'
ssh -i ~/.ssh/copland_quadra_test -o IdentitiesOnly=yes -N \
    -o ExitOnForwardFailure=yes -L 127.0.0.1:5901:/run/desk/screen mac@HOST
```

With the second command running, point a VNC viewer at 127.0.0.1 port
5901 on the testing computer. SSH handles authentication. The viewer
receives no additional password prompt. Use this TCP forward only on a
trusted, single-user testing computer because other local processes can
connect to it. End the tunnel with Control-C. Never expose it on the LAN.

**Control Panels > Remote Access** has three local switches. Turning off
SSH stops accepting connections and disconnects the viewer. Existing
SSH shells and tunnels remain authenticated until closed. Turning off
screen sharing removes the Unix socket. Clearing keyboard and mouse
control drops the current viewer. Reconnect for view-only access. Changes
persist on writable disks. The viewer cannot toggle these controls
through RFB. The user account panel and lock screen interrupt viewing.

One viewer can see the Copland desktop, including MacBox windows.
The server sends raw changed rectangles on request. For slow links
choose 8-bit true colour. 16- and 32-bit true colour are also supported.
Use RFB 3.8 or 3.3, a US keyboard layout and Meta or Super for Command.
Keypad keysyms retain their keypad identity in MacBox. The viewer's
Num Lock key maps to Apple Clear. Keypad navigation keysyms type the
corresponding digits, while dedicated navigation keys retain their actions.
Clipboard transfer, audio and pre-desktop boot screens are outside this
protocol. The view-only switch limits VNC input. It does not restrict
what an authenticated shell can run.

## Smoke test

For a disposable session with Finder at the front and an empty area at
(100,145), use a private local Unix socket instead of a TCP forward.

```sh
d=$(mktemp -d)
ssh -i ~/.ssh/copland_quadra_test -o IdentitiesOnly=yes -fN \
    -o ExitOnForwardFailure=yes -S "$d/ssh" -M -L "$d/view:/run/desk/screen" mac@HOST
python3 tools/nettest/remote-test.py "$d/view" "$d/shots"
ssh -S "$d/ssh" -O exit mac@HOST
```

The test opens a context menu, invokes Command-I and captures PPM files.
Run with `--view-only` after switching off remote input locally and
closing the panel. Keep captures private. From SSH, use `deskstat`,
`tail /run/desk/desk.log`, or `desk-app SimpleText` to investigate
launches. The last command stays attached to the application. Check
`/var/log/macbox-app-mac-SimpleText-1.log` for the first instance.
