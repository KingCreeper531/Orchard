# WSM ARM64 Application Translation Backend

WSM distinguishes clearly between execution modes:

1. **Native x86-64 Execution (Preferred)**: Universal Mach-O binaries (`FAT_MAGIC`) and x86-64 binaries execute natively inside the WHPX-accelerated x86-64 XNU guest with zero CPU translation overhead.
2. **ARM64-to-x86-64 Application Translation (Pinned Upstreams)**:
   - **`rebar`** (`upstream\rebar` in the checkout, pinned commit `4b233da`): Lightweight C/Objective-C ARM64 interpreter + x86-64 JIT + Mach-O loader + host framework bridge (`rebar-wrap` supports transparent LaunchAgent wrapping of ARM64-only `.app` bundles).
   - **`maclator`** (`upstream\maclator` in the checkout, pinned commit `2d2f5b3`): Rust-based ARM64 interpreter + x86-64 JIT + persistent AOT cache + arm64e dyld shared cache loader + ANGLE/Metal GPU bridge (verified upstream on ARM64 Chromium 157 and VS Code).
3. **Full-System ARM64 Emulation (Optional)**: `reims-vgpu` also supports ARM64 macOS guests via Ambrosia UEFI firmware under QEMU TCG (slow on x86-64 hosts, intended only for compatibility testing; native virtualization on future Windows ARM64 hosts).

## Automatic Routing in WSM

`wsm-appman` (`src/wsm-runtime/src/app_registry.cpp`) parses Mach-O headers (`MH_MAGIC_64`, `FAT_MAGIC`, `FAT_CIGAM`) on import:
- If an x86-64 slice exists (`X86_64` or `Universal`), `requires_arm64_translation = false`.
- If only an ARM64 slice exists (`Arm64`), `requires_arm64_translation = true` and `wsm-guest-agent` routes execution through `rebar` / `maclator` inside the macOS guest.
