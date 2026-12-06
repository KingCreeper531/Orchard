# WSM ARM64 Application Translation Backend

WSM distinguishes clearly between execution modes:

1. **Native x86-64 Execution (Preferred)**: Universal Mach-O binaries (`FAT_MAGIC`) and x86-64 binaries execute natively inside the WHPX-accelerated x86-64 XNU guest with zero CPU translation overhead.
2. **ARM64-to-x86-64 Application Translation (Pinned Upstreams)**:
   - **`rebar`** (`upstream\rebar` in the checkout, pinned commit `4b233da`): Lightweight C/Objective-C ARM64 interpreter + x86-64 JIT + Mach-O loader + host framework bridge (`rebar-wrap` supports transparent LaunchAgent wrapping of ARM64-only `.app` bundles).
   - **`maclator`** (`upstream\maclator` in the checkout, pinned commit `2d2f5b3`): Rust-based ARM64 interpreter + x86-64 JIT + persistent AOT cache + arm64e dyld shared cache loader + ANGLE/Metal GPU bridge (verified upstream on ARM64 Chromium 157 and VS Code).
3. **Full-System ARM64 Emulation (Optional)**: `reims-vgpu` also supports ARM64 macOS guests via Ambrosia UEFI firmware under QEMU TCG (slow on x86-64 hosts, intended only for compatibility testing; native virtualization on future Windows ARM64 hosts).

## Status in WSM: not wired in

Nothing in the shipped code path runs `rebar` or `maclator`: no WSM component builds, installs or
launches them; apps are opened with plain `/usr/bin/open` (`gui_open_command`) or NSWorkspace
(guest agent). Only their licenses are packaged. **ARM64-only Mac apps therefore can't run in WSM**, and WSM says so instead of
implying they will work (upstream issue #62):

- `src/wsm-runtime/src/app_compat.cpp` reads Mach-O headers (`MH_MAGIC_64`, `FAT_MAGIC`,
  `FAT_MAGIC_64`) and Info.plist (`LSMinimumSystemVersion`, XML or binary) and decides whether an
  app can run in the runtime's Intel macOS.
- Before installing, an `.app` folder is read on Windows (`POST /api/apps/preflight`); the manager
  and the Explorer handler ask before adding an app that can't run.
- Disk images and packages are checked inside macOS by `wsm-install.sh`, which reports each app's
  architectures and minimum macOS; such apps are kept but marked in the library.
- Launching a marked app explains why at once (`/api/apps/launch` returns `unsupported`), and
  `wsm-app-check.sh` still diagnoses apps added before architectures were recorded.

`requires_arm64_translation` in `apps.json` keeps its name for compatibility; it means "arm64 only".
