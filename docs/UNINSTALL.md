# Uninstalling Orchard

Orchard installs per user, without administrator rights. Uninstall it from **Settings → Apps → Installed apps → Orchard**
(or *Add or remove programs*). The uninstaller:

1. If macOS is still running, asks before stopping it. Stopping it this way is like pulling the plug, so save your
   work in Mac apps and shut macOS down in Orchard first.
2. Asks whether to **keep** your macOS runtime, Mac apps and settings, or **delete everything**. It defaults to
   keeping them. If you keep them, reinstalling Orchard into the same folder continues where you left off.
3. Closes Orchard Manager, its background service (`orchardd.exe`) and the runtime processes of this installation.
4. Removes Orchard's program files, its Start menu and Desktop shortcuts, every Mac app's Start menu and Desktop
   shortcut, the `.dmg`/`.pkg`/`.app` file associations and the "start when I sign in" entry. It does this in
   both modes, because they all point at programs that are being removed.
5. With **delete everything** it also removes all of Orchard's data folders listed below. That includes the folders on
   another drive that you chose with **Choose storage location**.

A silent uninstall (`unins000.exe /SILENT` or `/VERYSILENT`) stops macOS without asking and keeps the data. Add
`/REMOVEDATA` to delete it too:

```
"%LOCALAPPDATA%\Programs\Orchard\unins000.exe" /VERYSILENT /REMOVEDATA
```

If something can't be removed (a file in use, access denied), the uninstaller says so and lists what is left in
`%TEMP%\Orchard-uninstall.txt`.

## Where Orchard keeps things

`<Orchard>` is the installation folder, `%LOCALAPPDATA%\Programs\Orchard` unless you chose another one. Orchard keeps its data
there too. A developer override can move the data elsewhere: the `ORCHARD_ROOT` environment variable, or a folder named in
`%LOCALAPPDATA%\Orchard\root.txt` (current versions never write this file). The uninstaller only cleans the installation
folder.

### Program files (always removed)

| Path | What |
| --- | --- |
| `<Orchard>\bin\` | `orchard.exe`, `orchardd.exe`, `OrchardManager.exe`, `orchardlaunch.exe` |
| `<Orchard>\ui\`, `<Orchard>\src\orchard-guest\`, `<Orchard>\licenses\` | Manager pages, scripts copied into macOS, licenses |
| `<Orchard>\cache\cargo\bin\` | `reims-ctl.exe`, `reims-util.exe` |
| `<Orchard>\runtime\reims-ctl\qemu\current\`, `<Orchard>\runtime\reims-ctl\prebuilt\` | QEMU and the GPU firmware |
| `<Orchard>\unins000.exe`, `unins000.dat` | The uninstaller itself |

### Your data (kept or deleted, as you choose)

| Path | What |
| --- | --- |
| `<Orchard>\runtime\reims-ctl\vms\` | **The macOS disk** (`wsm-default\disk.qcow2`, 20 GB or more) with your Mac apps and files |
| `<Orchard>\runtime\reims-ctl\installers\` | The downloaded macOS installer (13–20 GB) |
| `<Orchard>\runtime\config\` | Settings, the app library (`apps.json`), the runtime's SSH key and password (`guest\`), the runtime registry (`reims-ctl\`), `storage-path.txt` |
| `<Orchard>\runtime\apps\`, `<Orchard>\runtime\templates\` | App icons; a template disk, if one was made |
| `<Orchard>\runtime\shared\` | The shared folder macOS sees as `/Volumes/Orchard-Shared`. **Files you put there are deleted with everything else** |
| `<Orchard>\fs\` | Orchard's share folder |
| `<Orchard>\cache\tmp\` | Temporary files from setup |
| `<Orchard>\cache\webview2\` | Orchard Manager's WebView2 data |
| `<Orchard>\logs\` | Setup and runtime logs, setup screen captures |

### Storage on another drive ("Choose storage location")

Setup can put the large folders on another drive. Orchard then creates `<chosen folder>\Orchard-Runtime\vms`, `installers` and
`tmp`, and turns `<Orchard>\runtime\reims-ctl\vms`, `<Orchard>\runtime\reims-ctl\installers` and `<Orchard>\cache\tmp` into
**directory junctions** that point to them. `<Orchard>\runtime\config\storage-path.txt` records the chosen
`...\Orchard-Runtime` folder.

With **delete everything**, the uninstaller deletes a junction's target only if it is exactly that recorded
`Orchard-Runtime\vms`, `installers` or `tmp` folder. It removes any other link as a link and leaves its target alone.
It deletes the `Orchard-Runtime` folder itself only when it is empty afterwards. It never follows a link inside the
folders it deletes.

### Outside the Orchard folder

| Location | What | Removed by the uninstaller |
| --- | --- | --- |
| Start menu `Programs\Orchard.lnk`, Desktop `Orchard.lnk` | Orchard's own shortcuts | Yes |
| Start menu `Programs\<App>.lnk`, Desktop `<App>.lnk` (older versions: `Programs\Orchard Apps\`) | Mac app shortcuts that run `<Orchard>\bin\orchardlaunch.exe` | Yes, only those that run this installation's `orchardlaunch.exe` |
| `HKCU\Software\Classes\.dmg`, `.pkg`, `.app` (default value) and `HKCU\Software\Classes\WSM.MacDiskImage`, `WSM.MacPackage`, `WSM.MacAppBundle` | File associations | Yes, if they still open this installation |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, value `Orchard` | Start Orchard when you sign in | Yes, if it starts this installation |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\{FC777B63-3C0A-4B29-9E05-817D50AA8BA9}_is1` | The *Installed apps* entry | Yes |
| `%LOCALAPPDATA%\Orchard\ssh\<id>\` | Protected copy of the runtime's SSH key, made when the Orchard drive can't restrict file permissions | With delete everything |
| `%TEMP%\Orchard-Update\`, `%TEMP%\orchard_stream_frame.ppm` | Downloaded Orchard updates, a streaming frame | With delete everything |
| Desktop (or `<Orchard>\logs`, `%TEMP%`): `Orchard-diagnostics-*.txt` and `.bmp` | Diagnostic reports you saved | No: they are yours |
| Taskbar pins of Mac apps | | No: unpin them by hand |

Older installations, set up before Orchard kept the runtime registry in `<Orchard>\runtime\config\reims-ctl\`, use
reims-ctl's shared registry instead. The uninstaller doesn't edit it.

Orchard does not turn Windows features on or off, so Windows Hypervisor Platform and the OpenSSH Client stay as they are.

## Removing Orchard by hand

Use this when the uninstaller is missing or failed.

1. Save your work in Mac apps. Shut macOS down in Orchard, quit Orchard from the system tray, and check in Task Manager
   that no `orchardd.exe`, `OrchardManager.exe`, `qemu-system-x86_64*.exe` or `reims-ctl.exe` is left.
2. **Remove storage junctions first.** Deleting a folder that contains a junction with Explorer or with
   Windows PowerShell 5.1's `Remove-Item -Recurse` can delete the files the junction points to. In Command Prompt:

   ```
   cd /d "%LOCALAPPDATA%\Programs\Orchard"
   type runtime\config\storage-path.txt
   dir /al runtime\reims-ctl cache
   rmdir runtime\reims-ctl\vms
   rmdir runtime\reims-ctl\installers
   rmdir cache\tmp
   ```

   `dir /al` lists the junctions. `rmdir` without `/s` removes a junction itself, never what it points to. On a real
   folder that isn't empty it just fails.
3. Delete the Orchard folder. If `storage-path.txt` named a folder, delete its `vms`, `installers` and `tmp` subfolders
   and then the `Orchard-Runtime` folder.
4. Delete the shortcuts, registry entries and folders from the table above that are still there. Only delete a
   registry entry that still names Orchard.

## Storage on a drive that is gone

If the drive holding the chosen storage location is disconnected, reformatted or gets another letter, or its
`Orchard-Runtime` folder is deleted, the Orchard Manager and the setup wizard say so. Earlier versions crashed at start
instead (issue #148). The message says which case it is: the drive isn't connected; the drive is there but
can't be read (locked by BitLocker, still starting up, offline or access denied); or the drive is readable and the
Orchard folders on it are gone. You can then:

- **Reconnect or unlock the drive** under the same letter, then select **Check again**. Nothing has changed. In the
  first two cases your macOS runtime is probably still intact, so try this before resetting.
- **Use the default location.** Orchard replaces the broken junctions with empty local folders. Nothing on the other drive
  is deleted. It renames `storage-path.txt` to `storage-path-before-reset.txt` and `runtime-ready.json` to
  `runtime-ready-before-reset.json`, then setup installs macOS again.

To go back to the old storage after a reset, close Orchard and stop setup. Then, in Command Prompt, replace each of the
three empty folders with a junction to the old folder. For example:

```
rmdir "%LOCALAPPDATA%\Programs\Orchard\runtime\reims-ctl\vms"
mklink /J "%LOCALAPPDATA%\Programs\Orchard\runtime\reims-ctl\vms" "E:\Games\Orchard-Runtime\vms"
```

Do the same for `installers` and `cache\tmp` (target `...\Orchard-Runtime\tmp`). Finally, rename both
`*-before-reset` files back.
