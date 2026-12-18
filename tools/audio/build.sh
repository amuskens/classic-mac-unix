#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
mkdir -p out/audio
clang -O2 -Wall -fobjc-arc tools/audio/bridge.m -framework AppKit -framework AVFoundation \
    -framework AudioToolbox -Wl,-sectcreate,__TEXT,__info_plist,tools/audio/Info.plist \
    -o out/audio/copland-audio
