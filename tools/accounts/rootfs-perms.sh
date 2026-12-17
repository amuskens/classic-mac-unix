#!/bin/sh
# Ownership and modes for the root filesystem tree in $1 (docs/accounts.md).
# Run as root in the build container, before it is packed into the initramfs
# (cpio keeps owners and modes; scripts/make-hda.sh unpacks that as root and
# mke2fs -d keeps them on the ext2 root too).
set -eu
cd "$1"
chown -R 0:0 .
chmod 0755 .
chmod 0700 root
chmod 1777 tmp
chmod 0644 etc/passwd etc/group etc/autologin
chmod 0600 etc/shadow
# doas refuses a configuration that others can write; nobody needs to read it
chmod 0400 etc/doas.conf
# The only set-user-ID programs: doas, and passwd (BusyBox's applet)
chmod 4755 usr/bin/doas usr/bin/passwd
# Home folders belong to their users (private, as on Mac OS X)
awk -F: '$3 >= 500 && $3 < 65534 && $6 ~ /^\/home\// { print $3, $4, $6 }' etc/passwd |
while read -r uid gid home; do
    mkdir -p ".$home"
    chown -R "$uid:$gid" ".$home"
    chmod 0700 ".$home"
done
