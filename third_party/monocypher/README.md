# Monocypher 4.0.2

Unchanged copies of `src/monocypher.c`, `src/monocypher.h`,
`src/optional/monocypher-ed25519.c` and `src/optional/monocypher-ed25519.h`
from the Monocypher 4.0.2 release (<https://monocypher.org/>, tarball
`monocypher-4.0.2.tar.gz`, SHA-256
`38d07179738c0c90677dba3ceb7a7b8496bcfea758ba1a53e803fed30ae0879c`).
Dual licence: 2-clause BSD or CC0 1.0, see [LICENCE.md](LICENCE.md). Both
are compatible with the GPL version 2.

`tools/update/copland-sig.c` uses only the Ed25519 functions (RFC 8032,
with SHA-512) from these files, to sign repository indexes on the build
machine and to check them on the Mac ([docs/update-repo.md](../../docs/update-repo.md)).
To update, copy the same four files from a newer release and run
`python3 tools/update/test-repo.py`, which checks the RFC 8032 test
vectors.
