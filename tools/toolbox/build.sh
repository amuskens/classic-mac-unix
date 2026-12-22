#!/bin/bash
# Build the Mac agent "Linux Toolbox" with Retro68 into
# out/toolbox/LinuxToolbox.bin (MacBinary, creator LTBX), and run the host
# unit tests of the Remote Toolbox charset and frame code and of the agent's
# front handling (tools/toolbox/front.h; NO_TEST=1 skips them).
# Install it with scripts/install-mac-apps.sh (System Folder:Startup Items).
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
O=out/toolbox
mkdir -p "$O"
if [ "${NO_TEST:-0}" != 1 ]; then
    cc -Wall -Wextra -O1 -Imacbox -o "$O/test_rtb" tools/toolbox/test_rtb.c
    "$O/test_rtb"
    cc -Wall -Wextra -O1 -o "$O/test_front" tools/toolbox/test_front.c
    "$O/test_front"
fi
"$R/bin/m68k-apple-macos-gcc" -O2 -Wall -Wno-multichar -Wno-array-bounds -ffunction-sections -Wl,-gc-sections \
    -o "$O/LinuxToolbox.code.bin" tools/toolbox/main.c
"$R/bin/Rez" tools/toolbox/toolbox.r -I"$R/RIncludes" \
    --copy "$O/LinuxToolbox.code.bin" -o "$O/LinuxToolbox.bin" -t APPL -c LTBX
ls -l "$O/LinuxToolbox.bin"
