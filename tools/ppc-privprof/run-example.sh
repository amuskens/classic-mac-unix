#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Example launch of a guest under the privprof plugin.
#
#   BASE=/path/to/guest-disk.img [BASE2=second-disk] [FW=/path/to/qemu-firmware-dir] \
#     [CPU=7450_v2.1] [OUT=run] [PLUGIN_ARGS=tbprof=off,align=on] ./run-example.sh
#
# The guest disks are never written: every run gets a throw-away qcow2 overlay
# backed by the original. Overlays and logs go to $WORK (default ./privprof-work).
# The QMP socket lets you take screenshots and send keys while it runs.
set -e
D=$(cd "$(dirname "$0")" && pwd)
WORK=${WORK:-$PWD/privprof-work}
OUT=${OUT:-run}
CPU=${CPU:-7450_v2.1}
PLUGIN=${PLUGIN:-$D/privprof.dylib}
mkdir -p "$WORK"
: "${BASE:?set BASE to the guest disk image}"
case $BASE in /*) ;; *) BASE=$PWD/$BASE;; esac
case ${BASE2:-/} in /*) ;; *) BASE2=$PWD/$BASE2;; esac
rm -f "$WORK/sys-ov.qcow2"
qemu-img create -q -f qcow2 -b "$BASE" -F "$(qemu-img info --output=json "$BASE" | sed -n 's/.*"format": "\([a-z0-9]*\)".*/\1/p' | head -1)" "$WORK/sys-ov.qcow2"
DRIVES="-drive file=$WORK/sys-ov.qcow2,if=ide,format=qcow2"
if [ -n "$BASE2" ]; then
  rm -f "$WORK/tools-ov.qcow2"
  qemu-img create -q -f qcow2 -b "$BASE2" -F "$(qemu-img info --output=json "$BASE2" | sed -n 's/.*"format": "\([a-z0-9]*\)".*/\1/p' | head -1)" "$WORK/tools-ov.qcow2"
  DRIVES="$DRIVES -drive file=$WORK/tools-ov.qcow2,if=ide,index=2,format=qcow2"
fi
exec taskpolicy -b nice -n 20 qemu-system-ppc -audio none ${FW:+-L "$FW"} \
  -accel tcg,thread=single,tb-size=256 -M mac99,via=pmu -cpu "$CPU" \
  -m 128 -g 640x480x32 -boot c -nic none -display none -serial null \
  -monitor none -qmp unix:"$WORK/qmp.sock",server=on,wait=off \
  $DRIVES \
  -plugin "$PLUGIN,out=$WORK/$OUT,siteiv=10${PLUGIN_ARGS:+,$PLUGIN_ARGS}"
