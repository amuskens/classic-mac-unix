#!/bin/bash
# Keep plaintext credentials outside the build tree. Reuse this Mac's
# existing test identity when rebuilding private optical media.
set -euo pipefail
cd "$(dirname "$0")/.."
umask 077
key=$HOME/.ssh/copland_g4_test
mkdir -p "$HOME/.ssh" out/g4-access
if [ ! -e "$key" ] && [ ! -e "$key.pub" ]; then
    ssh-keygen -q -t ed25519 -N '' -C copland-g4-test -f "$key"
fi
test -s "$key" && test -s "$key.pub" || exit 1
if [ ! -e "$key.password" ]; then openssl rand -hex 9 > "$key.password"; fi
test -s "$key.password"
ssh-keygen -lf "$key.pub"
hash=$(openssl passwd -5 -stdin < "$key.password")
case "$hash" in '$5$'*) ;; *) exit 1;; esac
cp "$key.pub" out/g4-access/id.pub
printf 'root:!:20000:0:99999:7:::\nmac:%s:20000:0:99999:7:::\nnobody:!:20000:0:99999:7:::\n' "$hash" >out/g4-access/shadow
