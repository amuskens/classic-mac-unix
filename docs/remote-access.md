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
boot. The first boot generates a host key on the writable system disk.
Keep booted disks private. Cloning a booted disk copies its host identity.
Dropbear accepts public keys only, denies root login and restricts logins
to the quadra-remote group. The public key file is root-managed. Host
key generation can take time on a real 68k machine.

## Connect

Find the IPv4 address in **Control Panels > Network**. Substitute it for
HOST below. On first connection verify the SSH fingerprint against the
output of `ssh-keygen -lf` on a trusted copy of the Quadra's
`/etc/remote/hostkey.pub`. A rebuilt disk generates a new host key.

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
