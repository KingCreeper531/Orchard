# Orchard

Orchard runs Mac apps on Windows. It is a modified version of **WSM, Windows Subsystem for
macOS** (https://github.com/mxhm11cr/WSM, by mxhm11cr and WSM contributors), used under the
Apache License 2.0. WSM's `LICENSE` and `NOTICE` apply to this code and are kept unchanged;
third-party components keep their own licences (see `THIRD_PARTY_NOTICES.md` and `LICENSES/`).

Orchard is not affiliated with, endorsed by or sponsored by WSM's authors or by Apple. macOS
is a trademark of Apple Inc.

## What Orchard changes

Every file changed since WSM commit `92e4b99` (where this fork started) is modified; the git
history lists each change and why. In short:

- **Name and look.** The Manager window and setup wizard are restyled after macOS (sidebar,
  toolbar search, icon grid, settings sheet; Installer-style setup). Windows-facing text says
  Orchard. New icon (`assets/brand/orchard-*.png`, drawn by `make-orchard-icon.py`).
- **Installer.** `packaging/orchard-setup.iss` builds `Orchard-Setup-<version>.exe`. It keeps WSM's
  AppId on purpose, so it replaces an installed WSM and keeps its macOS runtime, apps and
  settings; an installation in WSM's folder moves to `%LOCALAPPDATA%\Programs\Orchard`.
- **Updates.** Orchard updates from its own releases (github.com/KingCreeper531/Orchard), never
  from WSM's. It installs only installers signed with Orchard's release key
  (`packaging\sign-update.ps1`).
- **Faster opening.** Opening an app while macOS is starting no longer stalls the Manager: the
  app opens in the background once macOS is up.
- **Memory.** The Manager warns when Windows runs short of free memory (a likely cause of slow
  Mac apps), and recommends "Free memory when idle" on PCs with 16 GB or less.
- **Setup.** One click switches on Windows Hypervisor Platform; tips for Apple Account sign-in.
- **Older graphics cards (software Metal).** WSM's Mac graphics need a card with Vulkan 1.3. On
  an older one (Vulkan 1.2, such as NVIDIA's GTX 600 and 700 series) Orchard draws macOS's
  Metal graphics on the processor: Mesa's lavapipe driver, shipped in `runtime\metal-compat`,
  under a small Vulkan layer of Orchard's (`src/metal-compat`) that gives it the one clock the
  Metal translator also needs. Mac apps, Metal ones included, work, slower than on a newer card.
  If the translator refuses it, macOS falls back to VMware SVGA graphics (no Metal) rather than
  not starting. A 0.3.1-beta1 install on VMware SVGA moves onto software Metal at its next start.
- **Settings > Graphics.** Shows whether macOS draws on the graphics card, with software Metal or
  with basic graphics, and lets the user choose (`runtime\config\graphics-mode`; applied at the
  next start, a choice the PC can't do counts as Automatic). Choosing Software Metal again retries
  it after a refusal. "Leave room for Windows" limits software Metal to half the processor threads
  (`LP_NUM_THREADS`).
- **Free memory when idle, without the cold start.** A paused macOS gives its memory back to
  Windows (EmptyWorkingSet on QEMU) instead of being shut down; the next app wakes it. macOS
  still shuts down when that can't help (no page file) or Windows stays short of memory.
- **Keep apps warm.** Settings > Keep apps warm keeps up to three library apps running, hidden,
  inside macOS (`runtime\config\keep-warm`, one bundle id per line), so opening one only shows
  its window. Once macOS's desktop has been up and quiet for 30 s, each app that isn't running is
  started with `open -g -j` (again every 5 minutes, so a quit app comes back). This doesn't count
  as activity, so the idle pause still happens. Its windows stay off Windows until the user opens
  it (at most 60 s after the hidden start). Xcode can't be chosen: its first start asks for a
  password. macOS's running state can't be saved to disk (WHPX and the Metal device block
  migration), so this and the pause are the fast paths.
- **Windows programs in macOS.** Settings > Windows programs runs
  `orchard-guest/agent/orchard-wine-setup.sh` inside macOS. It installs Wine (Gcenx's
  wine-stable 11.0_1, the build Homebrew pins) and DXVK-macOS 1.10.3, both checked against pinned
  SHA-256s, as two apps:
  - "Windows Programs": Finder's default for .exe, .msi, .bat and .cmd; opened by itself, it
    lists the programs you've installed.
  - "Open on Windows": sends a program to Windows instead.

  Direct3D draws on the PC's graphics card through the virtual GPU, using MoltenVK on Orchard's
  Metal device. Direct3D 9 goes through Wine's Vulkan renderer, 10/11 through DXVK at feature
  level 11_0. The test programs in `src/orchard-wine/tests` check both on the RTX 3060 Ti.

  Kernel anti-cheat (EasyAntiCheat, BattlEye, Vanguard and others) can't run under Wine, and
  Orchard doesn't try to get around it. When "Windows Programs" finds one beside a game, it offers
  "Open on Windows" instead. A request reaches Windows only as a reporter line
  (`WINX <id> <size> <name>`), which is checked before anything happens:
  - the name must be a plain .exe/.msi name;
  - the file is fetched only from the handoff folder, by id;
  - the size must match;
  - Windows asks before running it (No is the default);
  - the copy in `%LOCALAPPDATA%\Orchard\From macOS` is marked as downloaded from the internet, so
    SmartScreen still applies (`windows_handoff.hpp`).
- **Lighter defaults on small PCs.** New setups on PCs with 10 GB or less turn on "Free memory
  when idle", and with software Metal "Leave room for Windows".
- **Beta updates.** Settings > Updates > Beta versions offers pre-releases too (the highest signed
  release); stable reads only GitHub's latest release.
- **Restore point.** At macOS's first start after an Orchard update, a qcow2 snapshot of its disk
  and copies of its settings files are kept for 14 days; Settings > Updates can restore or remove
  it (`src/orchard-runtime/src/update_snapshot.cpp`). Free up space removes it first.
- **Mac Desktop.** Shows the wallpaper, Dock and desktop icons while it is open.
- **Fixes.** Settings > Storage names the drive; the Add app tile no longer blinks. Setup runs
  without Inno Setup's RedirectionGuard: the Orchard it started inherited it, couldn't follow its
  own storage links and offered to reset storage on another drive. Should an Orchard still be
  started that way, it says to restart it instead, refuses the reset, and a failing request no
  longer stops `orchardd`.
- **Earlier work in this fork.** Mac desktop window, chosen shared folders, signed updates,
  storage on missing drives, clean uninstall, Apple-silicon app checks, API lock-down,
  experimental notifications, covered windows and drag-out (see the git log).

**Renamed from WSM.** Folders, files, programs (`orchardd`, `OrchardManager`, `orchard`,
`orchardlaunch`), code and new Macs' account are named Orchard. What a WSM or an earlier Orchard
left behind carries over:

- The install folder `Programs\WSM` moves to `Programs\Orchard` when setup runs (an update that
  an older build's updater starts stays in place, and moves at the next one; so does one whose
  folder is open in File Explorer). If the registry still names `Programs\WSM` after the folder
  moved, setup updates `Programs\Orchard`. Shortcuts to the old programs, taskbar pins included, are
  pointed at the new ones when Orchard starts, and so is the runtime registry's VM folder.
- A storage location chosen earlier keeps its name (`WSM-Runtime`); Orchard finds it by its path.
- Restore points taken before the rename (`wsm-pre-update`) can still be restored or removed.
- `WSM_ROOT`, `WSM_QMP_SOCKET` and `%LOCALAPPDATA%\WSM\root.txt` are still read.
- Macs set up from now on get the macOS account `orchard`. A Mac set up before keeps `wsm`: macOS
  lets nothing move a home folder while it runs, not even root at startup. Orchard reads which
  account each Mac has (`guest-user.txt` in its VM folder), and finds a hand-renamed one.

Kept on purpose, because installed copies depend on them and nobody sees them: the VM's id
`wsm-default`, the update manifest's format tag `wsm-update-v1`, taskbar ids `WSM.App.<bundle>`,
the id `local.wsm.<name>` of a Mac app without a bundle id, and the file types
`WSM.MacDiskImage`, `WSM.MacPackage` and `WSM.MacAppBundle`.
