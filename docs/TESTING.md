# Testing a local build against a real macOS runtime

The unit tests (`.\build.ps1 -Test`) cover parsing, policies and decisions, and need no macOS. This is the
end-to-end check: a locally built Orchard driving a real macOS Tahoe runtime. You don't have to build QEMU,
reims-ctl or the GPU firmware for it. You install the official release, then put your build of the Orchard
programs, Manager pages and guest scripts in its place with `scripts\dev-swap.ps1`.

Budget about two hours. Setup alone takes 40–60 minutes and downloads about 20 GB from Apple.

## 0. Before you start

- **Disk:** setup needs about 60 GB free on the drive that holds macOS. If C: is short, put the runtime on
  another NTFS drive in step 3 (that's also what tests the new storage pre-checks).
- **Windows:** "Windows Hypervisor Platform" turned on (Turn Windows features on or off), and a GPU with
  Vulkan 1.3. On AMD processors Orchard is less tested upstream, so note anything odd.
- **Build:** `.\build.ps1 -Test` passes on the commit you're testing.

## 1. Install the official release

1. From the [v0.2.6 release](https://github.com/mxhm11cr/WSM/releases/tag/v0.2.6) download
   `Orchard-Setup-0.2.6.exe` and `Orchard-Setup-0.2.6.exe.sha256`.
2. Check the hash in PowerShell. The two values must match:

   ```powershell
   (Get-FileHash .\Orchard-Setup-0.2.6.exe -Algorithm SHA256).Hash; Get-Content .\Orchard-Setup-0.2.6.exe.sha256
   ```

3. Run the installer (per user, no admin; it installs to `%LOCALAPPDATA%\Programs\Orchard`).
4. If Orchard opens at the end, **close the setup wizard without starting setup**, then quit Orchard from its tray icon.

## 2. Swap in your build

In a PowerShell window opened from the Start menu, in the checkout:

```powershell
.\scripts\dev-swap.ps1
```

Use a plain PowerShell window, not a terminal inside a Store/MSIX app: those apps see a private copy of
`%LOCALAPPDATA%`, so the swap (and `.\build.ps1`'s build folder) would land where Orchard never looks.

It stops Orchard's programs (and refuses while macOS runs), backs up the release's own files once to
`<Orchard>\dev-backup`, copies in the four programs, the Manager pages and the guest scripts, turns off automatic
updates, and writes `<Orchard>\dev-build.txt` naming the commit. Run it again after every rebuild.
`.\scripts\dev-swap.ps1 -Restore` puts the release back.

The four programs are always replaced together: since the local API needs a per-session key, an old and a new
`orchardd.exe` refuse each other (403).

## 3. Setup and storage pre-checks

Start **Orchard** from the Start menu. The setup wizard opens.

| # | Do | Expect |
|---|----|--------|
| 3.1 | Go to the Review step with the default location on a drive with less than ~60 GB free | "Free space" shows **Needs fixing** with the amount missing; Hypervisor Platform, GPU/Vulkan, memory and file system rows show their state |
| 3.2 | **Choose storage location…** → a folder on a drive with room (e.g. `D:\`) | The free-space row turns ready. (A FAT32 drive fails with a reason, exFAT gets a warning, a drive root or network share is refused) |
| 3.3 | Start setup and let it finish | macOS installs; `D:\Orchard-Runtime\vms`, `installers`, `tmp` exist and `<Orchard>\runtime\reims-ctl\vms` is a junction to it |
| 3.4 | `curl.exe -i http://127.0.0.1:17421/api/health` in PowerShell | `403` (no key); the Manager itself keeps working |

## 4. Apps that need Apple silicon (#62)

You need two apps: one Intel or Universal, one built only for Apple silicon. Many apps offer both downloads;
for example Visual Studio Code's **Apple silicon** `.zip` is arm64-only, its **Intel** one is not. Windows can
read an `.app` folder before installing it; a `.zip`, `.dmg` or `.pkg` is checked inside macOS while it installs.

| # | Do | Expect |
|---|----|--------|
| 4.1 | Add the Intel/Universal app | Installs and opens as before |
| 4.2 | Unzip the Apple-silicon `.zip` and drag the `.app` folder onto the Manager window | Before anything installs: it needs Apple silicon, "Add it anyway? It will be listed in your apps but won't open." Cancel adds nothing. (Not yet seen working: if dropping a folder does nothing at all, note it, since the file picker can't choose folders) |
| 4.3 | Do it again and select OK | Tile shows **Needs Apple silicon** |
| 4.4 | Open that tile | At once: why it can't run, and "Try to open it anyway?" Cancel does nothing; OK tries (expected to fail in macOS) |
| 4.5 | **Add** the Apple-silicon `.zip` itself (or a `.dmg`) from the Manager | Installs (checked in macOS, not before); the tile is marked the same way |
| 4.6 | Double-click an Apple-silicon `.dmg` in File Explorer | The install window runs; at the end Orchard says the app can't run in its macOS |

## 5. Mac desktop and full screen (#109, #134)

| # | Do | Expect |
|---|----|--------|
| 5.1 | Manager → **Mac desktop…** (also in the tray menu) | One Windows window with the whole macOS desktop, scaled to fit, correct aspect ratio |
| 5.2 | Move the mouse to the bottom edge | Dock appears without delay while the desktop window is open; after closing it the Dock behaves as before |
| 5.3 | Click, type, scroll, open Finder and Terminal in it | Input lands where expected (check the corners, too) |
| 5.4 | Drag a file from File Explorer onto the desktop window | macOS opens it, as with a drop on an app window |
| 5.5 | Ask for the desktop while macOS is stopped, then stop/quit before it boots | Nothing pops up later (the request is dropped, or expires after 10 minutes) |
| 5.6 | Put a Mac app window in full screen (green button) | Fills the Windows monitor, sharp, no stretching or black band on one side |
| 5.7 | While full screen: change Windows display scale (Settings → Display → Scale), then resolution; with two monitors, drag it across | Re-fits each time; clicks still line up |

## 6. Sharing Windows files (security)

Manager → Settings → **What macOS can see**. In macOS, check in Finder under `~/Windows` (and Terminal).

> **Use throwaway folders only.** Steps 6.3–6.5 try to change, move and delete shared files, and only a working
> build refuses. Make e.g. `D:\orchard-test\rw` and `D:\orchard-test\ro` with a few dummy files. Never use Documents,
> Desktop, a drive root or anything you'd miss.

| # | Do | Expect |
|---|----|--------|
| 6.0 | Before changing anything (a new installation) | **Only chosen folders** with your Desktop, Documents and Downloads (where Windows keeps them, OneDrive included); in macOS the Finder sidebar's Windows Desktop/Documents/Downloads open them, other folders aren't visible. An installation where macOS was set up before keeps **All drives** |
| 6.1 | **All drives** | A confirmation dialog first; then drives visible, as before |
| 6.2 | **Only chosen folders**, add a folder with **Add folder…** | A Windows confirmation dialog first; then only that folder is visible; Orchard's own folder is never listed |
| 6.3 | **Add read-only folder…** (or tick **Read-only**) | Files open in Mac apps; creating, editing, renaming, deleting fail. Also try `mv`/`cp` over a file in it from Terminal: refused |
| 6.4 | Try to overwrite or move a shared folder itself with `mv`/`cp -R` from Terminal | Refused; nothing on Windows deleted |
| 6.5 | Remove or rename a chosen folder in File Explorer | Listed as "(not found)", not silently dropped; nothing else gets shared instead |
| 6.6 | **Nothing** | `~/Windows` is empty or unmounted |
| 6.7 | In macOS Terminal: `curl -i http://10.0.2.2:17421/api/share` | `403`: macOS can't read or change Orchard's settings |
| 6.8 | Open a second dialog (e.g. add a folder) while one is open | Refused with a message, the first stays; the Manager stays responsive while a dialog is open |

## 7. Storage health (#148)

Only with the runtime on another drive. **Stop macOS and quit Orchard first.**

1. Rename `D:\Orchard-Runtime` to `D:\Orchard-Runtime-x`, start Orchard.
   Expect: no crash; the Manager says the Orchard folders on that drive are gone, with **Check again** and **Use the
   default location**. Don't reset.
2. Quit Orchard, rename the folder back to `D:\Orchard-Runtime`, start Orchard, select **Check again**.
   Expect: the message goes away and macOS starts normally.

The other cases (drive disconnected, locked by BitLocker) are covered by unit tests; test them only with a drive
you can safely disconnect.

## 8. Updates

| # | Do | Expect |
|---|----|--------|
| 8.1 | Settings → Updates | Shows **Orchard 0.2.7-dev**, so you can see the swapped-in build is running |
| 8.2 | Same place | "Updates are off in this development build…"; no **Check now** button and no "Install updates automatically" row |
| 8.3 | Leave Orchard running for a day (or set your clock forward) | It never offers an update, and `runtime\config\update-checked` isn't written |

This fork has no release source of its own. It shares the original Orchard's installer ID, so installing an official
release would replace the fork; that's why updates are off. To update, build and swap again (or run
`build-installer.ps1`). A fork that publishes its own releases sets the source at build time with
`/DORCHARD_RELEASE_REPO="owner/name"`. Signature checking of a downloaded update is covered by `orchard_update_verify_tests`.

Installing the official Orchard over the fork by hand (its own installer, or `winget upgrade mxhm11cr.WSM`) still
replaces it: don't do that unless you want to go back.

## 8b. Microphone (probably already there: verify, nothing new to build)

Setup turns the runtime's audio on (`reims-ctl set wsm-default --audio true`). The reims-ctl version Orchard pins
appears to give the VM a virtio sound input device on DirectSound, which macOS drives itself; with no recording
device on Windows it records silence. Nobody has checked this end to end in Orchard yet.

| # | Do | Expect / write down |
|---|----|--------|
| 8b.1 | Windows Settings → Privacy & security → Microphone: "Let desktop apps access your microphone" on | — |
| 8b.2 | Start macOS. Check `<Orchard>\runtime\reims-ctl\` logs (or `vm.toml`) for the QEMU command line | Write down any `virtio-sound`, `audiodev`, `dsound` parts |
| 8b.3 | Mac desktop → System Settings → Sound → Input | A device is listed; its level moves when you speak |
| 8b.4 | Record a few seconds (e.g. QuickTime Player → New Audio Recording, or Voice Memos) | A Mac permission prompt appears **as a Orchard window** (write down if it doesn't); the recording has your voice |
| 8b.5 | Watch the Windows microphone indicator in the taskbar | Write down whether it's on all the time macOS runs, or only while recording |
| 8b.6 | Change the default recording device in Windows while macOS runs | Write down whether macOS follows, or needs a restart of macOS |

If 8b.3 shows no device, the fix is in reims-ctl's QEMU arguments or Orchard's extra arguments
(`src/orchard-runtime/src/runtime_host.cpp`), not in macOS.

## 8c. Experimental: covered windows, notifications, dragging files out

These are written but have **never run against macOS**. Each is off unless its file exists in
`<Orchard>\runtime\config\` (create an empty file, then quit Orchard from its tray icon and start it again): `experimental-covered-windows`,
`experimental-notifications`, `experimental-drag-out`. Delete the file to turn it off again. Steps for each are
below; if one misbehaves, turn it off and write down what happened.

### Covered windows (`experimental-covered-windows`)

macOS captures windows that another app's window covers (up to 4, about 3 images a second each) and sends
them as JPEG; Orchard uses them only for the covered parts. Log: `<Orchard>\logs\window-stream.log`.

| # | Do | Expect / write down |
|---|----|--------|
| C.1 | Turn it on, open two Mac apps, move one window partly over the other | The log says the capture is on, then "first image from macOS", **or** one "can't capture (reason)": write the reason down |
| C.2 | Reason `unavailable` | macOS 26 no longer offers the capture call to scripts; this approach can't work. Stop here |
| C.3 | Reason `no-screen-recording-permission` or `blank-image` | In the Mac desktop window: System Settings → Privacy & Security → Screen Recording. Write down which entry appears (osascript? sshd?), allow it, restart Orchard |
| C.4 | With it working: watch the covered part of the back window while its content changes (e.g. a clock, a video) | The covered part shows the real content and updates, instead of old or flat-coloured pixels |
| C.5 | Look closely where real and captured pixels meet, at rounded corners, at a window partly off screen, and while resizing a covered window | Write down colour seams, blur, black corners |
| C.6 | Leave 2–4 covered windows for 10+ minutes; watch macOS's Activity Monitor (osascript memory, CPU) and how typing feels | Memory stays flat, windows keep updating. If the window list stops updating, turn it off and note it |

### Notifications (`experimental-notifications`)

Orchard reads macOS's notification database about once a second and shows new notifications as Windows
notifications (plain text, at most 5 per 10 seconds, the rest summed up). Log: `<Orchard>\logs\notifications.log`.

| # | Do | Expect / write down |
|---|----|--------|
| N.1 | Turn it on; in Mac Terminal run `osascript -e 'display notification "hello" with title "Orchard test"'` | A Windows notification "Orchard test / hello" |
| N.2 | If nothing appears, read the log | Write down the line. "Full Disk Access" means: Mac System Settings → General → Sharing → Remote Login (i) → **Allow full disk access for remote users** on, restart Orchard, try again |
| N.3 | Still nothing: in Mac Terminal, `ls ~/Library/Group\ Containers/group.com.apple.usernoted/db2/` | Write down whether `db` exists (macOS 26 may keep it elsewhere, or record nothing while Orchard keeps Notification Center's popups off) |
| N.4 | A notification from a Mac app you added to Orchard (e.g. a Calendar or Reminders alert) | Shown under that app's name and icon; clicking it brings the app forward |
| N.5 | Run the N.1 command 10 times quickly | 5 notifications, then one "N more Mac notifications" |
| N.6 | While it runs, use Mac apps normally | Windows still move and update as before |

### Dragging files out (`experimental-drag-out`)

Drag a file from Finder (or a Mac app) out of its Orchard window and drop it in File Explorer or on the desktop.
Always a copy, never a move. Up to 64 files and 512 MB, copied within 30 seconds while the button is held; folders are skipped. Copies from the Mac disk are marked as downloaded from the internet, so Windows warns before running them. Log: `<Orchard>\logs\window-stream.log`.

| # | Do | Expect / write down |
|---|----|--------|
| D.1 | Turn it on. Drag a file from a Finder window out onto the Windows desktop | The **first** drag after starting may do nothing (it learns macOS's starting point); try again |
| D.2 | Drag a file from Finder (Mac disk, e.g. Mac Documents) onto the desktop | The Mac drag is cancelled (the file stays where it was in Finder) and a copy with the same name appears on the desktop. Its Properties show "This file came from another computer" |
| D.3 | Same with a file under ~/Windows or the "Windows Documents" sidebar item, into an Explorer window | No copy is made: you get the real Windows file (Explorer copies it as usual). A file in a folder that isn't shared is skipped |
| D.4 | Hold Ctrl or Shift while dropping | Still a copy |
| D.5 | Names with an apostrophe, accents/emoji, and a file called `CON.txt` | Arrive with sensible names; nothing outside the drop target is written |
| D.6 | Select text in a Mac app by dragging past the window's edge | No files appear (old drag contents aren't reused) |
| D.7 | Drag from Finder in list view and icon view; drag from Photos or Mail | Finder works in both; Photos/Mail do nothing (they don't offer file paths) |
| D.8 | If nothing ever happens: read the log | Write down "baseline not known yet" / "no usable pasteboard reply" or other lines. Also note whether files from Mac Desktop/Documents fail while others work (macOS privacy for SSH) |


## 9. Our own installer and uninstall (last)

The swap leaves the official uninstaller in place, so uninstalling needs an installer built from this checkout.
It uses the runtime parts of your installed Orchard and needs Inno Setup 6:

```powershell
winget install JRSoftware.InnoSetup
```

```powershell
.\packaging\build-installer.ps1 -BinDir .\dist\dev-build
```

`-BinDir .\dist\dev-build` packs the same ready-made build the swap used. If you built it yourself with `.\build.ps1`,
leave `-BinDir` out and it uses that build instead. This makes `dist\Orchard-Setup-0.2.7-dev.exe` (and its `.sha256`). Its installer and its uninstall script have not
been compiled or run before this test, so watch for errors.

| # | Do | Expect |
|---|----|--------|
| 9.1 | Run `dist\Orchard-Setup-0.2.7-dev.exe` over the installed Orchard | Upgrades in place: macOS, apps, settings and storage on D: are kept; Settings shows 0.2.7-dev; `dev-build.txt` and `dev-backup` may stay (harmless) |
| 9.2 | Settings → Apps → Orchard → Uninstall; to "Keep your macOS runtime, Mac apps and settings?" answer **Yes** | Programs and shortcuts gone, `.dmg/.pkg/.app` no longer open with Orchard; `runtime\` and `D:\Orchard-Runtime` still there |
| 9.3 | Install `Orchard-Setup-0.2.7-dev.exe` again | macOS starts without being set up again |

> **Only if you're done with Orchard:** uninstall and answer **No** (delete everything), then confirm. That deletes the macOS disk
> (about 20 GB+, setup must run again), your Mac apps and settings, and the `D:\Orchard-Runtime` folders Orchard created.
> It doesn't touch anything else on D:. Check afterwards that `D:\` holds everything else it held before.

## 10. Finish

- `.\scripts\dev-swap.ps1 -Restore` to go back to the official 0.2.6 (only before step 9), or keep the build.
- Logs for anything that failed: `<Orchard>\logs\`. Note the commit from `<Orchard>\dev-build.txt` with each result.
