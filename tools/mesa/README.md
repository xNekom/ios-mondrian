# Mesa for mondrian

Mesa 25.0.7 for the iOS 16 arm64 userland, with freedreno's msm back end driven
through the kernel's `MondrianGPU` service instead of Linux's DRM. Measured on
the phone: CoreAnimation gets a Mesa `FD725` context and draws through it into
the display's IOSurface with no CPU copy (`1 drawn in place, 0 pictures copied
out`, 9 ms a frame). `glcopy=1` still forces the old readback path, 5.7 s a
frame at 1440x3200.

- `mondrian-drm/` — the libdrm Mesa's freedreno is built against here.
  `drmOpenWithType("msm")` opens `MondrianGPU` and one request is one
  `IOConnectCallStructMethod` whose selector is the low byte of the ioctl code,
  with Linux's `include/uapi/drm/msm_drm.h` structures unchanged both ways. A
  buffer's memory is mapped by its GEM handle (`mondrian_drm_map`, the stand-in
  for `mmap`); `drmGetVersion` reports 1.7/"msm", the softpin-era interface the
  kernel implements. `mondrian_drm_surface()` describes an IOSurface and
  `drmPrimeFDToHandle()` imports it through the port's request `0x7e`.
- `mondrian-darwin.patch` — the Mesa edits: `dep_libdrm` replaced by the shim,
  `src/freedreno/drm` built on Darwin, buffers mapped and unmapped through it,
  no shader disk cache (a Mach-O library has no build id), OSMesa able to create
  the GPU's screen instead of only the software one, and the OSMesa
  `osmesa_st_get_egl_image()` hook that turns an IOSurface ID into that surface's
  texture (`osmesa_surface_resource()`, request `0x7e`). `gl_osmesa.c` in
  `tools/gpu` calls `glEGLImageTargetTexture2DOES` with that ID. It also adds
  the A725/A730 compute-shader warm-up Turnip emits at the start of every
  command buffer (`fd6_emit_init_cmdbuf_start_a725_quirk`, called from
  `fd6_emit_restore` when `info->a7xx.cmdbuf_start_a725_quirk` is set).
- `mondrian-gpu-writes.patch` — the CPU-write announcements: every buffer the
  CPU wrote (uploads, staging maps, direct buffer maps, state and descriptor
  blocks) carries `MSM_SUBMIT_BO_CPU_WRITE` on the next submission, so the
  kernel writes back only those with `gpusyncwrites=1`. The direct map path in
  `resource_transfer_map_unsync` and the shadow staging map are marked too
  (the texture upload path behind the home-screen text/icon glitches of
  2026-12-17).
- `mondrian-small-heaps.patch` — 64 KiB freedreno heap blocks instead of
  4 MiB (and `blocks[4096]` per heap), and a 64 KiB
  `u_upload_create_default` persistent upload buffer instead of 1 MiB: the
  kernel writes the whole heap block / upload BO back on every submission
  that touches it, so the smaller units cut the writeback from ~370 µs to
  28-44 µs of sync per submit (measured with 64 KiB heaps + the 64 KiB
  uploader: 39-44 µs idle, 71-73 µs active, 12-20 buffers, no >256 KiB
  buffer; 16 KiB blocks were tried first and gave 28 buffers / 47-50 µs sync
  for no net gain). Kernel buffer limit and handle hash are in xnu 0654.
- `mondrian-no-warmup.patch` — disables the A725/A730 command-buffer-start
  warm-up added by `mondrian-darwin.patch` (`MONDRIAN_NO_WARMUP` in
  `fd6_context.cc` and `fd6_emit.cc`): the speculative Turnip compute
  dispatch is the first command of the boot submission that wedges with
  `gpusyncwrites=1`, and a libOSMesa built without it ran 24 boots with no
  fence gate (21 with the CP started; 3 failed at the separate GMU HFI race
  fixed in xnu 0657) against 2 of 12 wedged with it enabled. The code stays
  compiled for reference and the conditions can be flipped in a local tree
  for an A/B. Applied after the small-heaps patch when the marker is absent.

## Build

```
tools/mk-mesa-ios.sh                              # fetches Mesa 25.0.7
MESA=/path/to/mesa-25.0.7 tools/mk-mesa-ios.sh    # a tree instead; patched in place
```

Needs Xcode with the iphoneos SDK, ninja, python3 and GNU bison 3 (`brew
install bison`; the script puts `/opt/homebrew/opt/bison/bin` first). It makes
its own meson venv, so no global meson is needed. A `MESA=` tree is edited in
place, so point it at a scratch checkout. After changing
`mondrian-darwin.patch`, the script applies the base diff once (its marker is
`meson.build` naming `mondrian-drm`) and then only the hunk sets a tree from
before them lacks: the A725 warm-up (`fd6_context.h`), the framebuffer-fetch
barrier (`freedreno_batch.h`) and the a7xx binning packet (`fd6_gmem.cc` naming
`CP_SET_BIN_DATA5_OFFSET`). An edit to an existing hunk needs a fresh
`out/mesa/mesa-25.0.7`. The CPU-write and small-heap patches are applied after
the base patch when their markers (`MSM_SUBMIT_BO_CPU_WRITE`,
`FD_BO_HEAP_BLOCK_SIZE (64`, `MONDRIAN_NO_WARMUP`) are absent. In WSL: `source tools/wsl/env-ios.sh`
first, then run the script with `OUT=` pointing at a scratch directory (the
same toolchain builds the GL library).

The result is in `out/mesa/stage/`: `libOSMesa.8.dylib` (ad-hoc signed,
install name `/usr/lib/libOSMesa.8.dylib`), `gl.xml` (Mesa's GL registry, for
entry point lookup) and `exported-gl.txt` (the `gl*` symbols it exports).
`out/mesa/` also holds the source, the venv, `cross.ini` and the logs, and is
gitignored.

At runtime the dylib creates the freedreno screen from `MondrianGPU` and falls
back to softpipe when that fails (`OSMESA_SOFTWARE=1` forces the fallback).

## What is missing

- **Relocations.** `GEM_SUBMIT` refuses `nr_relocs != 0`; freedreno's msm back
  end uses softpin (`GEM_INFO` GET/SET_IOVA) for every command buffer, so
  nothing this build sends carries one, and nothing imported can be placed.
- **Syncobjs.** `drmSyncobj*` returns `ENOSYS`, and `drmGetCap` reports no
  capability: freedreno waits on the fence the kernel returns (`WAIT_FENCE`).
- **Cache visibility.** freedreno asks for write-combined buffers (`MSM_BO_WC`)
  and expects its writes to be in the GPU's view; the buffer is the kernel's
  `IOBufferMemoryDescriptor`, so that stays the kernel's to guarantee, untested.
- **Presentation.** The no-copy IOSurface path is written but untested: the
  IOSurface texture is drawn into in place, but the display still reads the
  surface and copies it to the panel. A GPU blit/presenter (the `fb_gpu=1`
  path in the willow/topaz ports) is the next step after the copy is gone.

## Kernel side

`iokit/Kernel/arm/MondrianGPU.cpp` (patches 0181, 0182) with the bring-up in
`bsd/dev/mondrian_gpu.c`; state and traps in
[`docs/MONDIAN_GPU.md`](../../docs/MONDIAN_GPU.md).
