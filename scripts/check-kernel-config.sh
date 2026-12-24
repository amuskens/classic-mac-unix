#!/bin/sh
# check-kernel-config.sh FRAGMENT .config: every option the fragment asks for
# is in the kernel. Kconfig drops one with an unmet dependency, or one that a
# new kernel has renamed, without a word.
set -eu
missing=$(grep -E '^CONFIG_[A-Za-z0-9_]+=' "$1" | grep -vxFf "$2" || :)
[ -z "$missing" ] && exit 0
echo "The kernel configuration lacks:" >&2
echo "$missing" >&2
exit 1
