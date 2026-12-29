# Working in this repository

Copland OS: Linux on 68k Macs, with classic Mac OS running natively in
MacBox processes. Start with [README.md](README.md) and the page in
[docs/](docs/) for the area you are changing.

## Branches, worktrees and pull requests

These rules apply to every agent, including subagents.

- Never commit to `main` and never edit files in the main checkout. Do each
  task in its own git worktree, on its own branch created from `main`:
  `git worktree add .claude/worktrees/NAME -b AREA/TOPIC main`.
  `.claude/worktrees/` is ignored by git.
- Name branches by area and topic, like the existing ones:
  `macbox/low-depth-video`, `perf/quadra-timebase`, `desktop/...`,
  `finder/...`, `powerpc/...`, `docs/...`.
- One topic per branch. If two agents work at the same time, each gets its
  own worktree and stays out of the files the other is changing.
- Finish a task by committing, pushing the branch and opening a pull
  request with `gh pr create --base main`. A task is unfinished while its
  work exists only in a worktree.
- Open every pull request against `main`, including one that builds on
  another open branch. Say in the body which pull request it includes
  until that one merges.
- Never merge a pull request, force-push a shared branch or delete a
  branch that has unmerged work. The owner merges in the GitHub UI.
- A subagent that was told not to push leaves its commits on its branch
  and reports the branch name. The agent that started it opens the pull
  request.
- Remove a worktree once its pull request has merged:
  `git worktree remove .claude/worktrees/NAME`.

## Commits and pull request text

- Write the subject as one plain sentence that says what changed, as in
  `git log`. Put the reason and the trade-offs in the body.
- In the pull request, say what was tested and on what (host tests, QEMU,
  or which real Mac) and what was not tested. A QEMU timing is not a
  measurement of a real 68k Mac.
- Record measurements under `out/` (ignored by git) and put the figures
  that matter in the docs or the pull request.

## Limits

- Do not download or commit ROMs, Apple system software or other
  copyrighted programs. Use only what the build scripts already find
  locally.
- Run benchmarks on a real Mac one at a time. Two agents must not measure
  on the same machine at once.
- Hold the Quadra lock for anything that touches the real Quadra 610
  (`ssh quadra`, copying files, installs, reboots, benchmarks, even a
  quick look). Only one agent holds it at a time:
  `tools/quadra/quadra-lock acquire BRANCH "what for" -l MINUTES`, then
  `renew BRANCH` before the lease runs out and `release BRANCH` when
  done, or wrap the work in `tools/quadra/quadra-lock run BRANCH "what
  for" -- CMD...`. If it is busy, `quadra-lock status` says who holds it
  and why: work in QEMU or Snow meanwhile, or wait with `-w SECONDS`.
  Never break another agent's lock unless its lease has expired; only
  the owner uses `quadra-lock break`.
- New code is GPL version 2 or later. Do not copy in code under GPL
  version 3 only or any licence incompatible with GPL version 2. Record
  any outside code in [COPYRIGHT.md](COPYRIGHT.md) (see
  [CONTRIBUTING.md](CONTRIBUTING.md)).
- Kernel changes go in `patches/` as numbered patches in the existing
  style. Keep the portable C reference beside any m68k assembly fast path
  (see [docs/desktop-portability.md](docs/desktop-portability.md)).
