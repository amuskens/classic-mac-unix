# Network volumes in Copland Finder

Use **Go > Connect to Server…** (Command-K). Type the full address including
the share or volume. Tab moves through the fields. Return connects. Finder
opens the volume in a regular folder window. Dragging files between a
network volume and a different filesystem copies them.

Use **Go > Network** (Command-Shift-K) to see connected volumes. Select a row
and click Open or Disconnect. You can also double-click a volume, or use
the arrow keys and Return. Going up from the top of a share returns to
Network. Last Server recalls the most recent successful address during
the Finder session. Finder does not save passwords.

| Server | Example address | Access |
| --- | --- | --- |
| SMB | `smb://nas/Projects` | Read and write as allowed by the server |
| AppleShare over TCP | `afp://192.168.1.8/Public` | Read-only guest |
| AppleShare over EtherTalk | `atalk://42.7:4/Public` | Read-only guest |

For SMB use a username or `DOMAIN\user` and password, or leave both blank
for guest access. Signed NTLMSSP is requested for accounts. SMB1 is disabled.
IPv4 addresses and DNS names work with the IP transports. You can specify
a port after the host, for example `smb://nas:1445/Projects`. The defaults
are 445 for SMB and 548 for AFP/TCP. Use spaces directly in share names.
Enter credentials only in the dedicated fields. Network lists mounts
rather than scanning the LAN. Select unique share names, up to 63 bytes.

Classic AppleTalk uses a decimal network number, node and socket. The example
uses network 42, node 7 and socket 4. Supply the actual AFP service socket
if it differs. On the first connection Linux sets up EtherTalk Phase 2 on
eth0 for that network if the interface has no AppleTalk address. Use a
directly attached network. Zone browsing, name lookup and serial LocalTalk
are unavailable. QEMU user-mode networking carries SMB and AFP/TCP.
EtherTalk needs an Ethernet link that passes AppleTalk frames.

AppleShare uses AFP 2.x and the No User Authent guest login. The server
must offer both. The client reads data forks, uses classic long names and
limits volume names to 27 bytes. It caches up to 4094 entries per mount.
Reconnect to refresh cached directories. Resource forks, character set
conversion, file offsets beyond 2 GiB and authenticated AFP are unsupported.
For classic Mac applications transfer an archive preserving Mac metadata.

## Implementation and tests

Rebuild the kernel and initramfs together with `scripts/build.sh`. CIFS
and FUSE are built in. Finder sends a request on a private socket to
`doas -n /usr/bin/desk netmount`. The helper checks the desktop user and
uses a single directory component under the root-owned
`/run/desk/Network`. The mounts use nosuid, nodev and noexec. The Linux
SMB driver handles SMB sessions. Each AppleShare mount has a FUSE process
running under the desktop account. No MacBox is needed.

Run `python3 tools/desktop/appletalk-test.py` for the isolated virtual
Ethernet test. The test peer provides a single guest volume at 42.7:4.
For a separate guest-enabled Samba or Netatalk test server, run
`python3 tools/desktop/network-test.py smb://10.0.2.2:14455/Public`
or `python3 tools/desktop/network-test.py afp://10.0.2.2:15488/Public`.
These examples use QEMU's host address and nonstandard test ports.
The tests boot without user disks and exercise the Finder connection
and disconnect controls.
