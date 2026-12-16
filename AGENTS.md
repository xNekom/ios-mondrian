# Working on ios-mondrian

This is a fork of `dipa-studio/ios-sweet`. The sweet half (Redmi Note 10 Pro,
SM7150) is the reference implementation and works; the mondrian half (POCO F5
Pro, SM8475) is the port being done here.

- Read `NOTES.md` first: the port state, the measured hardware facts and the
  traps that already cost time. `docs/MONDIAN_PORT.md` is the work list (the
  hardware delta, what is done, what each remaining subsystem needs). Keep both
  in sync with the code.
- Read `TREE-OWNERS.toml` before touching a subsystem: it says which owner and
  branch own that area. Read `UPSTREAM-TRIAGE.toml` before importing from a
  donor: it records the watermark already reviewed and the verdict per commit.
- Load the skill for the subsystem before re-deriving a trap
  (`.github/skills/<id>/SKILL.md`, the one directory both Copilot and OpenCode
  read). Update it in the same commit that pays for a new trap.
- `tools/boards.py` is the reference for every number the shim and the kernel
  patches share; `shim/board.h` is its copy for the bare-metal half. Change
  both together, and prefer reading the live device tree (the shim prints it)
  over guessing a value.

## Repository checks

`python3 tools/check-agent.py` is the whole gate and fails when a rule here has no check.

| Id | Check |
| --- | --- |
| R01 | Relative links in the root docs and `docs/*.md` resolve |
| R03 | No tracked text file carries CRLF |
| R04 | No device capture or disk image is tracked |
| R05 | No credential in a first-party file |
| R06 | `tools/boards.py` and `shim/board.h` carry the same numbers |
| R07 | Every `.github/skills/*/SKILL.md` names its own directory |
| R08 | Patch numbering, hunk headers and tool syntax (`tools/validate-repo.py`) |
| R09 | The first-party tests under `tools/tests` pass |
| R10 | No first-party tool writes or defaults to Android's `boot_b` |

## Safety: what can and cannot brick the phone

This phone is a dedicated test unit: the high-level partitions may be erased
and flashed freely, the iOS root (`darwin`) included and without a workstation
backup, because a reachable fastboot restores the device.

- **Never written:** `xbl`, `xbl_config`, `abl`, `tz`, `hyp`, `modem*`,
  `persist`, `uefi*`, `uefisecapp` and every other low-level image the stock
  ROM ships. A cooked image there bricks the boot chain irreversibly. The
  `modem` FAT was overwritten during the 2026-12-01 ADSP experiments; restoring
  it needs the user's approval.
- **Writable:** `boot_a` (the iOS shim, which boots `darwin`), `vendor_boot`
  (only after a verified dump: the shim reads its live device tree), `init_boot`
  / `recovery` if present, and the iOS-root partition `darwin`. `boot_b` is
  Android's kernel and is never written; the flashing tools default to `boot_a`
  and refuse any other slot (R10). `userdata` stays Android's, and the GPT layout
  is not changed.
- Prove a `boot_<slot>` image with `fastboot boot` and pin the target with
  `fastboot getvar current-slot` first. `tools/flash-root.sh` still asks before
  every write, and every destructive step waits for the user. Fastboot access
  is the real disaster baseline.

## Never build an image from guessed addresses

The shim takes the framebuffer and the UFS host from the device tree, and
`mkadt.py` / `mkpayload.py` refuse a board whose values are still provisional
(`--allow-provisional` is the deliberate way past that).

- **A mondrian image must carry `usb=2`.** With `usb=1` `mondrian_usb_probe`
  stops at the probe: the phone boots to SpringBoard with no USB at all - no
  console ring, no control channel - and only the hardware buttons reach
  fastboot. `tools/boards.py` carries it and `mkpayload.py` refuses a mondrian
  payload without it (`--allow-silent-boot` for a deliberate test); never
  assemble that command line by hand.
- The boot arguments live in `tools/boards.py`; the non-obvious ones, including
  the 607-byte ceiling, are explained in `docs/MONDIAN_PORT.md`.
- Keep device dumps, serial numbers and downloaded Apple artifacts out of git.

## The development loop

Load `mondrian-device-cycle` before any RAM boot, `tools/wsl` script or flash,
and `xnu-patch-stack` before touching `xnu/patches-mondrian`; the invariants
below must hold even when a skill is not loaded.

- **One command per experiment.** `tools/wsl/cycle.sh <cmd> "<args>"` builds,
  boots from RAM, proves which kernel is running and runs the ring commands. A
  build is ~10-15 minutes and a boot ~2.5, so a second question in the same
  boot is free while a repeated boot is not. Userspace-only changes (the Metal
  dylib, the CA bundle, app-side hooks) skip the build, the payload and the
  flash: `tools/wsl/cycle-userspace.sh LABEL` pushes them, reboots through the
  ring and returns the triage. `tools/ring-triage.py RING [--expect NAME=
  PATTERN[=N]]` prints the kernel banner, the boot-args diffed against
  `tools/boards.py`, crash counts per process and the Metal counters, and turns
  a boot into a test. A slot written while the phone is attached to WSL fails
  silently and boots the previous image: `tools/wsl/flash-rider.sh` detaches,
  waits for fastboot on the host and verifies the write.
- **A failed boot disables RAM boots until the slot is re-activated.** Re-run
  `fastboot --set-active=<current-slot>`; without it every `fastboot boot` is
  refused with `Failed to load/authenticate boot image: Not Found`. `cycle.sh`
  does this and retries (`ATTEMPTS=N`) because a boot after an XNU run can also
  die at the shim handoff.
- **Prove the kernel before trusting any answer.** A dead RAM boot falls back
  to the active slot, so compare the ring's `Darwin Kernel Version` with the
  kernel on disk; "command not found" means "old kernel" as often as "bug". Check a
  build from a script file, never an inline PowerShell `grep` whose quotes are
  stripped.
- **Never pipe a build, flash or daemon.** Log to a file and read the exit
  status: a pipe dies of SIGPIPE or hides the `fastboot flash` failure. Start
  daemons with `setsid ... </dev/null > log 2>&1 &`, and never edit a script
  that is still running.
- **Every WSL script attaches the phone itself.** Redo `usbipd attach --wsl`
  and the `192.168.7.1` address inside each script (WSL shuts down between
  calls), look the bus id up by USB id (`1209:0001`/`18d1:d00d`) and wait for
  `cdc_ether` instead of sleeping.
- **A change needs a grounded claim, and doubt means donors and the web.** A
  probe or a fix is written only when a measured value, a donor, mainline or the
  vendor source names it. When the next step is not backed by one, stop and
  read the donor in `docs/REFERENCE_PORTS.md` implementation against
  implementation, not just its constants, then mainline, the vendor kernel and
  the upstream patch or file on the web. An assumption that contradicts a donor
  is a bug in the assumption, not in the donor. The SM8450 ADSP needed the 2026
  generic PAS service's SHM bridge and the hakios donor's RPMh batch sequence;
  both were found by reading those sources, not by another boot.
- **Ask the vendor before writing a driver.** The live device tree and the
  vendor source answer in minutes what a boot cannot.
  `raw.githubusercontent.com` rate-limits (429), so
  `cdn.jsdelivr.net/gh/<owner>/<repo>@<sha>/<path>` serves the same file. Blobs
  and configs come from the stock ROM (`tools/super-extract.py`), not from the
  phone. **`fastboot boot` refuses our OrangeFox images** (measured twice,
  `Bad Buffer Size`); the recovery boots when `boot_b` holds an Android kernel
  and `recovery_b` the OrangeFox ramdisk (`fastboot reboot recovery`), the
  documented route for reading the ring (`docs/MONDIAN_PORT.md`, "Exporting the
  full console ring").
- **Instrument before you poke.** One dump that answers the whole question -
  full view depth, `userInteractionEnabled`/`hidden`/`alpha` per view,
  `-[UIApplication sendEvent:]` for where a touch lands - settles in one boot
  what a dozen narrow probes cannot. Guard every generic selector with
  `respondsToSelector:` (an unguarded `contentSize` aborted SpringBoard), never
  trust a truncation (a depth cap hid the Control Center's content), and pick
  touch targets from the frames, not the pixels.
- **SPMI: the map is the truth.** A peripheral's PPID is `(sid << 8) |
  peripheral`, not its DT address: pm8350b's haptics at `0xf000` is `0x3f0`,
  while the SID-0 VADC is `0x031`. `tools/usb-ring.py spmimap` dumps the 540
  entries the bootloader left; check the owner bits before touching anything,
  because reading a peripheral another processor owns wedges the arbiter.
- **Declare before you build.** A missing `extern`/prototype (`delay`, `hz`,
  `sp_apid_owner`) is the commonest failure and costs a ten-minute build.
- **Patches come from a diff of the staged series.** Stage with
  `tools/wsl/series-stage.sh <last>`, `diff -u` the files before and after, and
  run `tools/check-patches.sh`; diffing against the *build* cache duplicates
  whatever the last build already applied.

## Documentation rules

The `.md` files are for the next developer, not for the session that wrote
them. A fact that only mattered while debugging is not documentation.

- **A discovery is documented in the same turn that measures it.** A boot, panic,
  register dump or file inspection goes into `NOTES.md` (hardware facts and
  traps) or the work list before the next experiment runs, and a conclusion it
  disproves is deleted in that edit rather than left for the next reader to
  trust. A fix that depends on the fact lands with it.
- **Edit in place, never append.** `NOTES.md` has no changelog: rewrite its
  state section when the state changes, and delete what it replaces. A new
  dated entry is only justified if the date itself carries meaning (a policy
  decision, the first boot of a subsystem). When in doubt, fold the fact into
  the existing section.
- **Dates only, never times.** Write `2026-10-23`; never add the hour of the
  day, never append a wall-clock time or a timezone (`UTC`, `CEST`, "local").
  Durations are fine ("about four minutes").
- **No session ephemera.** No CI run ids, job numbers, image or kernel hashes,
  byte sizes, `/tmp` paths, `adb`/`fastboot` transcripts, "photo pending" or
  narration of what you tried and discarded. If a number is needed to reproduce
  something it belongs in `tools/`, and the doc points there. A commit hash is
  allowed only when it is the sole pointer to work outside the tree.
- **Every paragraph must answer "what do I do with this?"** Keep measured
  hardware values, invariants that break silently, symptoms paired with their
  cause and fix, the commands a newcomer needs and the source of a number. Drop
  reasoning that only justifies a decision and anything duplicated from another
  doc.
- **One home per fact.** Hardware facts and traps in `NOTES.md`, work items and
  the hardware delta in `docs/MONDIAN_PORT.md`, procedures and layout in
  `README.md`, per-patch state in `xnu/patches-mondrian/README.md`, the
  emulator in `docs/QEMU_TESTING.md`, boot arguments in `tools/boards.py`.
  Cross-link instead of repeating; if two files disagree, fix the wrong one
  rather than adding a third statement.
- **Write for the reader, in English, in the present tense.** Observations and
  guesses are labelled (`measured`, `expected`, `TODO`), not woven into prose.

## Repository hygiene

- **Nothing durable outside the repository.** `out/`, `shim/out/` and
  `xnu/out*/` hold build products and are ignored; a script that passes a check
  belongs in `tools/` in the same turn, never in a temporary directory.
- **Commit completed changes, then push from a host that holds the
  credentials.** On macOS `git push` uses the keychain helper; inside WSL it
  stops at `could not read Username for 'https://github.com'`, so there the
  push runs from PowerShell. The hosted CI workflow has been cancelled at
  dispatch since 2026-11-17, so build with `tools/wsl/build-kernel.sh` and do not
  wait for a CI run.
- **One branch per change:** `feat/`, `fix/`, `docs/`, `chore/`, `test/`.
  `mondrian` is the main line and only takes boot-proven bases. Hardware
  probes live on their own branch and merge only with a green build and a
  device pass; merging one probe into another forces a kernel rebuild for
  every hypothesis. Do not rewrite published history: branch a new line
  from the current base instead of rebasing a pushed one.
  `TREE-OWNERS.toml` assigns each area its owner, branch and checkout so
  parallel work cannot overwrite a tree another owner is building.
  `UPSTREAM-TRIAGE.toml` keeps a watermark and a verdict for every upstream
  branch; each new branch needs an entry there or it is not tracked.
  Messages are English and `type(scope): lowercase summary`, no trailing
  period. Code and documentation are separate commits.
- **Import code with attribution:** `git cherry-pick -x <sha>`, or
  `Co-authored-by: Name <email>` when copying by hand.
- **One checkout, one owner.** Work in your own clone or worktree. In a tree you
  do not own, never run `git checkout -- <path>`, `restore`, `reset --hard`,
  `clean -f` or `stash`: the work it hides is not recoverable by anyone else.
  Run `git status --porcelain` before anything destructive and snapshot
  (`git diff > patch`, untracked files copied out) before the first delete.
- **A tag marks a proven state.** Only `boot-proven-YYYYMMDD`, on a commit
  whose image reached SpringBoard; the message carries the ring's
  `Darwin Kernel Version` line and the console excerpt. Per-session and
  per-round tags are noise: the rollback anchor is the pushed commit.

## iOSOnAnd tracker

The port is at https://hackios.appaiproxy.com/device/poco-f5-pro. Read
`node cli.mjs status-get --device poco-f5-pro` before a change, then record what
a build, log or test shows: `node cli.mjs status-set poco-f5-pro <area>
works|in-progress|broken --detail "<evidence>" --source "<commit or log>"`. Use
`--os`, `--version`, `--photo` when they apply; unproven stays `unknown` and
progress goes out with `node cli.mjs update poco-f5-pro <files> --text "..."`.
The token stays in `TRACKER_TOKEN` or the CLI login.

New code is Rust (boot/loaders, UEFI via `uefi`, host/flash tools, daemons,
driver logic behind a thin C/C++ shim); C/C++ only for XNU, IOKit's C++
interfaces, existing C/C++ patches and vendor ABIs. Python is dev-only. Reuse
iOSPlus10 (MIT) before writing a tool. OneiOS carries an MIT `LICENSE` since
2026-11-29, so its code may be reused with attribution; `docs/REFERENCE_PORTS.md`
keeps the per-file licence and what each donor actually proves.

## Models and subagents

The primary model does `tools/`, patch ports, docs, log reading and the first
diagnosis. A subagent gets exact paths, the minimal diff and the error, never
whole files, and returns a patch applied here.

**Parallelise the reading, not the device (measured 2026-12-08).** Independent questions
that need only the repository go out as several `general`/`explore` subagents at once -
one question each, one file set each, so no two write the same file - while the primary
keeps the phone, the builds and the docs. Measured: five at once returned the fusion
design, the donor verdict, the dock-noise mechanism, the silent CA fallback and the
switcher's real cost inside the time one build takes, and two of them corrected
instruments the primary had been trusting (`fusable` counted to zero by construction;
`rp`/`kpx` cannot move with a runtime merge). Each prompt carries its own paths, the
measured facts it must not re-derive, and the rule that it neither edits the tree nor
touches the device.

- Two failures on one compile error, patch refusal or bug; bare-metal shim/MMU,
  UFS/SPMI and pre-flash audits: `lowlevel` (`.opencode/agents/lowlevel.md`,
  `opencode-go/glm-5.3`).
- Opaque XNU panics and early `launchd`/`backboardd` hangs after that:
  `kernel-expert` (`.opencode/agents/kernel-expert.md`, `opencode-go/gpt-6-luna#xhigh`).

## Skills

Load the skill for the subsystem from `.github/skills/<id>/SKILL.md` before
re-deriving a trap; the directory is the list.
