# ARM64 (Apple silicon) Mac apps in Orchard

Orchard runs macOS for Intel (x86-64) in QEMU, accelerated by the Windows Hypervisor Platform.
Mac apps run in it as follows:

- **x86-64 and universal apps** (Mach-O `MH_MAGIC_64` for x86-64, or `FAT_MAGIC` / `FAT_MAGIC_64`
  with an x86-64 slice) run natively, without translation.
- **arm64-only apps can't run.** Intel macOS has no arm64 code at all: no Rosetta in reverse and
  no arm64 slices of its system libraries. Orchard ships no translator for them.
- **macOS for Apple silicon can't run either.** It starts only on Apple's hardware or under
  Apple's Virtualization framework on an Apple silicon Mac. reims-ctl's arm64 profile
  (`vmapple`) needs an arm64 host with HVF or KVM; on Windows x86-64 its QEMU is built for
  x86-64 guests alone (see `packaging/patches/reims-ctl-windows-arm64-tcg.patch`, which adds
  the opposite case: x86-64 macOS emulated by TCG on Windows on arm64).

## Third-party translators: licenses only

`NOTICE`, `THIRD_PARTY_NOTICES.md` and the packaging scripts name two third-party ARM64 user-mode
translators, `rebar` and `maclator`, and the release packages their licenses. Neither is part of
this checkout (there is no `upstream` folder), no Orchard component builds, installs or launches
either, and their abilities haven't been verified here.

## What Orchard does instead

Apps are opened with plain `/usr/bin/open` (`gui_open_command`) or NSWorkspace (guest agent).
Orchard says up front that an arm64-only app can't run instead of implying it will (upstream
issue #62):

- `src/orchard-runtime/src/app_compat.cpp` reads Mach-O headers (`MH_MAGIC_64`, `FAT_MAGIC`,
  `FAT_MAGIC_64`) and Info.plist (`LSMinimumSystemVersion`, XML or binary) and decides whether an
  app can run in the runtime's Intel macOS.
- Before installing, an `.app` folder is read on Windows (`POST /api/apps/preflight`); the manager
  and the Explorer handler ask before adding an app that can't run.
- Disk images and packages are checked inside macOS by `orchard-install.sh`, which reports each app's
  architectures and minimum macOS; such apps are kept but marked in the library.
- Launching a marked app explains why at once (`/api/apps/launch` returns `unsupported`), and
  `orchard-app-check.sh` still diagnoses apps added before architectures were recorded.

`requires_arm64_translation` in `apps.json` keeps its name for compatibility; it means "arm64 only".
