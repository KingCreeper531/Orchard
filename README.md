<p align="center"><img src="assets/brand/orchard-256.png" width="128" alt="Orchard icon"></p>
<h1 align="center">Orchard</h1>
<p align="center"><strong>Mac apps on Windows</strong></p>
<p align="center"><a href="https://github.com/KingCreeper531/Orchard/releases/latest"><b>Download the latest Orchard installer</b></a></p>

Orchard runs macOS in the background on your PC and shows each Mac app in its own window on the Windows desktop, with its own taskbar button. You add apps from the Orchard library, open them like Windows programs, and quit Orchard from the system tray when you're done.

Orchard is still being worked on. Most things work, some don't yet, and results depend on your PC and the app.

[![Watch the Orchard trailer (0:56)](docs/media/orchard-trailer-poster.jpg)](docs/media/orchard-trailer.mp4)

![The Orchard library: Safari, App Store and the System Apps folder, with Xcode and iOS Simulator in the sidebar](docs/media/orchard-library.png)

## What it does

- **Mac apps in Windows windows.** Each app gets its own window and taskbar button. Resize from the edges, and the app's own menus show up on hover.
- **App library.** Add a `.dmg`, `.pkg` or `.zip` with **Add app**, or download from the App Store. Orchard can also make Start menu and desktop shortcuts.
- **System Apps.** Finder, System Settings, Terminal, Activity Monitor, Notes, Preview and the rest of macOS's own apps, in one folder.
- **Mac Desktop.** The whole macOS desktop in one window, with its wallpaper, Dock and desktop icons.
- **Xcode and iOS Simulator** have their own places in the sidebar. Xcode comes from Apple, so you need an Apple Account for it. iOS Simulator comes with Xcode.
- **Windows programs in macOS.** Settings > Windows programs sets up Wine inside macOS, with DXVK for Direct3D games on your graphics card. You can then open a Windows `.exe` from Finder.
- **Open on Windows.** Programs that can't run in macOS, such as games with anti-cheat, can be handed back to Windows. Orchard asks you first, and Windows checks the file the same way it checks a download.
- **Your Windows files.** Your drives are in Finder under **Windows**, with Desktop, Documents and Downloads in the sidebar. You choose how much macOS can see: everything, only chosen folders or nothing.
- **Shared clipboard and drag and drop** between Mac apps and Windows.
- **Older graphics cards.** A card without Vulkan 1.3, such as an NVIDIA GTX 660, still works: Orchard draws macOS's graphics on the processor instead, slower than on a newer card. Settings > Graphics shows which one macOS uses and lets you switch.
- **Memory.** "Free memory when idle" gives macOS's memory back to Windows a couple of minutes after the last Mac app closes. "Keep apps warm" keeps up to three apps open in the background so they open faster.
- **Updates.** Orchard checks for updates once a day and only installs releases signed with Orchard's release key. Turn on **Beta versions** to get test versions first. After each update Orchard keeps a restore point of macOS for 14 days, in case the update breaks something.

## Screenshots

**System Apps**

![The System Apps folder: Finder, System Settings, Terminal, Calculator, Notes and more](docs/media/orchard-system-apps.png)

**Settings**

![Orchard Settings: macOS Tahoe running, Mac app size on Auto, Windows programs set up, graphics on the graphics card](docs/media/orchard-settings.png)

## Getting started

### What you need

- Windows 10 (21H2 or newer) or Windows 11 on an Intel or AMD PC, with virtualization turned on in the BIOS. Setup checks for Windows Hypervisor Platform and can switch it on for you.
- At least 6 GB of RAM; 16 GB is better. Xcode needs about 4 GB for macOS, and iOS Simulator at least 8 GB and 6 processor cores, set in Settings.
- About 40 GB of free space, on an SSD if you can.
- An internet connection: setup downloads macOS from Apple.

Windows on ARM64 PCs can install Orchard too, but macOS then runs in software emulation, several times slower. This hasn't been tested much on Orchard.

### Installing

1. Download `Orchard-Setup-<version>.exe` from [the releases page](https://github.com/KingCreeper531/Orchard/releases/latest).
2. Run it. The installer isn't code-signed, so Windows may say it "protected your PC": choose **More info**, then **Run anyway**.
3. Open Orchard and follow the setup. It downloads macOS from Apple and installs it, which takes about an hour.
4. Add an app, or open one from System Apps.

Orchard uses the same install slot as WSM, so installing Orchard over WSM keeps your macOS, apps and settings. Installing WSM afterwards would replace Orchard.

To update, use Settings > Updates, or run a newer installer over your installation. Your macOS and apps stay.

To uninstall, use Windows **Installed apps**. The uninstaller asks whether to keep or delete macOS and your Mac apps. [docs/UNINSTALL.md](docs/UNINSTALL.md) lists everything Orchard stores and how to remove it by hand.

### Apple Account

Most Mac apps don't need one: download their `.dmg` or `.pkg` and add it with **Add app**. The App Store and Xcode do. Create the account at [account.apple.com](https://account.apple.com) or on an iPhone or iPad, then sign in inside Orchard. Apple often refuses to create new accounts on a virtual Mac, and sometimes refuses sign-in on one too. iMessage and FaceTime need real Apple hardware and usually don't work.

## How it works

```text
Windows desktop and the Orchard window
        ↓
orchardd: runs macOS, streams each Mac window into a Windows window, forwards input
        ↓
macOS in QEMU, with Windows Hypervisor Platform and a virtual graphics card
        ↓
Mac apps
```

macOS runs in QEMU using Windows Hypervisor Platform. A virtual graphics card passes macOS's Metal graphics to your real one through Vulkan. A small helper inside macOS reports its windows, and orchardd shows each one as a Windows window.

## Project structure

- `src/orchard-core` — checks the PC and starts macOS.
- `src/orchard-runtime` — orchardd: the background service, app library, setup and window streaming.
- `src/orchard-compositor` — draws Mac windows as Windows windows.
- `src/orchard-manager` — the Orchard window: library, setup and settings.
- `src/orchard-guest` and `src/orchard-guest-agent` — the helpers inside macOS.
- `src/orchard-wine` — Windows programs in macOS (Wine and DXVK setup, test programs).
- `src/metal-compat` — software Metal for older graphics cards.
- `src/orchard-services` and `src/orchard-proto` — services and shared message definitions.
- `tests` — tests; `packaging` — the installer.

## Building from source

On a PC with Visual Studio 2022 or newer ("Desktop development with C++"), run `.\build.ps1` from the checkout (add `-Test` to run the tests). It finds CMake, fetches the WebView2 SDK if it's missing and builds the Orchard programs. On a deep checkout path it builds under `%LOCALAPPDATA%\Orchard-build` to stay inside MSBuild's 260-character limit. The runtime parts are built with `scripts\build-reims-vgpu.ps1`.

The installer is built with `packaging/orchard-setup.iss` (Inno Setup) and needs the prepared runtime binaries and firmware.

## Problems and contributing

Report problems on [Orchard's issues page](https://github.com/KingCreeper531/Orchard/issues), not WSM's. Include a diagnostic report if you can (see [SUPPORT.md](SUPPORT.md)). Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a pull request. Report security problems privately as described in [SECURITY.md](SECURITY.md).

## License and credits

Orchard is a modified version of [WSM, Windows Subsystem for macOS](https://github.com/mxhm11cr/WSM), by mxhm11cr and WSM contributors, used under the [Apache License 2.0](LICENSE). [ORCHARD.md](ORCHARD.md) lists what Orchard changes. WSM's [NOTICE](NOTICE) applies, and third-party components keep their own licenses ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

Orchard builds on QEMU, reims-vgpu, OpenCore, EDK2, Wine, DXVK, MoltenVK and other projects. It isn't affiliated with WSM's authors, Apple or Microsoft. macOS and related marks belong to Apple Inc.; Windows belongs to Microsoft Corporation.
