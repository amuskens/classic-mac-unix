#!/bin/bash
# Optional disk-only server, built in the same container as the desktop.
set -euo pipefail
cd "$(dirname "$0")/.."
docker run --rm -v "$PWD":/src -v "${BUILD_VOLUME:-apple-linux-work}":/work apple-linux-build bash -ec '
cd /work
v=dropbear-2026.95
mkdir -p dl /src/out/remote
test -f dl/$v.tar.bz2 || curl -fL --retry 3 https://matt.ucc.asn.au/dropbear/releases/$v.tar.bz2 -o dl/$v.tar.bz2.part
test -f dl/$v.tar.bz2 || mv dl/$v.tar.bz2.part dl/$v.tar.bz2
echo "931b8ed5e8f5493951af656bf0e52164e7cc49a073f8942fabb580472680ad36  dl/$v.tar.bz2" | sha256sum -c
tar xf dl/$v.tar.bz2
cd "$v"
cat >localoptions.h <<END
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 1
END
CFLAGS="-m68030 -Os" ./configure -q --host=m68k-linux-gnu --disable-zlib --disable-syslog --disable-lastlog --disable-wtmp --disable-utmp --disable-wtmpx --disable-utmpx
rm -f dropbearmulti
make -s -j4 LDFLAGS="-static -no-pie" PROGRAMS="dropbear dropbearkey" MULTI=1 STATIC=1
m68k-linux-gnu-strip -o /src/out/remote/dropbearmulti dropbearmulti
'
