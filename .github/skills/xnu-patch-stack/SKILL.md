---
name: xnu-patch-stack
description: Add, reorder, rebase and validate the numbered 00NN patch series in xnu/patches-mondrian, and drive the CI that builds the kernel. Use when creating or fixing a patch, when a patch stops applying, when porting a sweet patch to mondrian, or when a CI run must be dispatched and its artifact flashed.
---

# The patch stack

The kernel is not edited in place. Everything is a numbered patch applied to
pristine XNU 8796; `tools/wsl/build-kernel.sh` applies the series and builds
the kernel locally (the hosted CI has been cancelled at dispatch since
2026-11-17).
`xnu/patches/` is sweet's series, `xnu/patches-mondrian/` is this one. Both
start at `0001`; a number is only comparable inside its own series.

## The trap that costs the most

A patch that does not apply is skipped with a warning in a skip-on-failure
build, so a "built" log can mean "your feature is not in this kernel". 0010
(the early framebuffer) was lost this way for a day. Always run the local
check before building or pushing:

```sh
tools/check-patches.sh                 # xnu/patches-mondrian, exits 1 on failure
tools/check-patches.sh xnu/patches     # sweet
NO_STAGE=1 tools/check-patches.sh      # skip the 00XX-stage-*.sh scripts
XNU_SRC=/private/tmp/xnu-full tools/check-patches.sh   # reuse a tree
```

The word to look for is the final `NN/NN patches apply`; when the second number
grows, the first must grow with it. 0085 lives on the `display` branch, so
`mondrian` legitimately reports 85 while the tree has 86 patch files.

On a machine without macOS, `tools/wsl/build-kernel.sh` applies the same series
to `xnu-8796.141.3` and stops on the first patch that does not apply; its log is
`xnu/out/kernel-linux.log` (`docs/BUILD_LINUX.md`).

## Authoring a patch

Keep a staged tree of the current series state and derive the patch from a
diff, never from an editor buffer:

```sh
cp -Rc /private/tmp/xnu-full /private/tmp/st87        # APFS clone, instant
$EDITOR /private/tmp/st87/bsd/dev/mondrian_ufs.c
diff -u --label a/bsd/dev/mondrian_ufs.c --label b/bsd/dev/mondrian_ufs.c \
     /private/tmp/xnu-full/bsd/dev/mondrian_ufs.c \
     /private/tmp/st87/bsd/dev/mondrian_ufs.c \
  > xnu/patches-mondrian/0087-<slug>.patch
```

- Prepend `diff --git a/<path> b/<path>` and a short rationale in the patch
  header. A new file needs `new file mode 100644` instead of the `---` line,
  otherwise `git apply` / `patch -p1` disagree.
- One patch, one reason. "Add X and also fix Y" cannot be bisected later.
- The commit message mirrors the patch title (`xnu 0086: ...`), and the body
  says what the previous boot proved and what the new build answers.
- Keep `NOTES.md` (handoff) and `docs/MONDIAN_PORT.md` (work list) in the same
  commit when a patch changes the plan.
- **A "redefinition" error means the series was applied twice, not that the
  patch is wrong.** `build-kernel.sh` skips its reset when `$WORK/.series-state`
  already holds the series hash, and `git reset --hard` alone leaves the files a
  patch *creates* in place (they are untracked, so the next `git apply` appends a
  second copy of every hunk it adds to them). Delete the state file and run
  `git reset --hard && git clean -fdx` in the cache tree, then rebuild. A patch
  that adds a command to `mondrian_usb.c` also needs a name that is not already
  taken there -- `kill` is a pid.

Reordering or rebasing: edit the staged tree until it matches the target
state, then regenerate every patch that moved. `tools/apply-series.py` and
`tools/port-series.py` exist for bulk work; the latter carries a sweet patch
across to the mondrian series and is the right tool when porting `0030`
(writes) or `0047` (persistent log).

Regenerating an existing patch (the 2026-10-23 way, when the staged tree is
gone): the pristine cache is `research/xnu-src-8796` (committed, resettable
with `git checkout -- .`). Copy it, run the stage scripts and the series
without the patch being regenerated, `commit` that as *stateA*, apply the
fix (copy the function from the working file you have), `commit` as *B*, and
the patch is `git diff stateA..B -- <file>` -- never hunks counted by hand,
which was what failed three times for 0087. Two more traps paid for that
day: base the diff on the **series** (before the patch), not on
"series + the old version of the same patch" -- corrections to lines the
patch itself ADDS turn into edits of preimages that do not exist yet, and
the checker fails with "does not apply"; and
`/private/tmp/dxblocal/xnu` can look clean while the kernel binaries still
contain all the patches (the objects were compiled while the tree was
patched): verify `git log -1` and `git status` before trusting that tree as
a source.

## CI

The hosted workflow has returned "The configuration
'macos-14-arm64-us-default' is not supported" and cancelled every dispatch
since 2026-11-17: it cannot produce an artifact. Build with
`tools/wsl/build-kernel.sh` (Windows/WSL2) or `tools/build-kernel-local.sh`
(Mac) and do not wait for a run. The commands below are kept for the day the
workflow is fixed:

```sh
gh workflow run xnu.yml --repo xNekom/ios-mondrian --ref mondrian -f board=mondrian
gh run list  --repo xNekom/ios-mondrian --limit 3
gh run watch <id> --repo xNekom/ios-mondrian
```

- A push builds only on branches `main` and `mondrian`. Any other branch needs
  the explicit dispatch above.
- `--repo` is mandatory: without it the command targets `dipa-studio/ios-sweet`
  and returns HTTP 403.
- Concurrency is per ref with `cancel-in-progress`. Pushing to `mondrian`
  cancels an in-flight `mondrian` run, and **a cancelled job reports
  `conclusion: failure`**. Before believing a compile error, check
  `gh run view <id> --json jobs`: `cancelled` is not `failure`. The same view
  distinguishes a real error from GitHub infrastructure noise ("The job was
  not acquired by Runner of type hosted", "Internal server error").
- Artifact: `xnu-kernel-mondrian/kernel.development.mondrian` plus
  `SHA256SUMS`.

## From artifact to screen

```sh
gh run download <id> --repo xNekom/ios-mondrian -D /tmp/mk87
cd /tmp/mk87/xnu-kernel-mondrian && shasum -a 256 -c SHA256SUMS
cd - && KERNEL=/tmp/mk87/xnu-kernel-mondrian/kernel.development.mondrian \
     bash tools/phone-deploy.sh build          # -> /tmp/boot-mondrian.img
```

Then flash `boot_a` (the iOS shim slot, e.g. `tools/wsl/flash-image.sh
--no-build`) and reboot, and read the photo with the `xnu-fb-console-triage`
skill. Never write `boot_b`: that is Android's kernel. Writable partitions are
`boot_a`, `darwin` (the iOS root) and `vendor_boot` after a verified dump;
`xbl`, `abl`, `tz`, `hyp`, `modem*`, `persist`, `uefi*`, `vbmeta` and `dtbo`
are never written.
