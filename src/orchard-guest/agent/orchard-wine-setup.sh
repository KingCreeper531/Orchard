#!/bin/zsh
# Runs inside the macOS runtime (as the runtime user, passwordless sudo). Sets up Windows programs:
# Wine (Gcenx's macOS build, as Homebrew's wine-stable cask pins it) with DXVK-macOS for Direct3D
# 10/11, both checked against pinned SHA-256s, in two apps:
#   /Applications/Windows Programs.app  opens .exe/.msi/.bat files in macOS (Finder's default for
#                                       them); opened by itself, lists installed Windows programs.
#   /Applications/Open on Windows.app   hands a file to Orchard on Windows, which asks there before
#                                       running it (Open With, or offered for anti-cheat games).
# Windows' C: drive is ~/Library/Application Support/Orchard/Windows. Direct3D draws on the Mac's
# GPU (Orchard's virtual GPU, the PC's graphics card): Direct3D 9 through Wine's Vulkan renderer,
# 10/11 through DXVK, both on MoltenVK.
#
#   orchard-wine-setup.sh            set up, or update to the pinned versions (keeps C:)
#   orchard-wine-setup.sh --remove   remove both apps (keeps C: and the download cache)
#
# Output: "STAGE <text>" / "ERROR <text>" on stderr, "OK <wine version>" on stdout at the end.
setopt NULL_GLOB
stage() { echo "STAGE $*" >&2; }
fail() { echo "ERROR $*" >&2; exit 1; }

WINE_FILE=wine-stable-11.0_1-macos-x64.tar.xz
WINE_URL=https://github.com/Gcenx/macOS_Wine_builds/releases/download/11.0_1/$WINE_FILE
WINE_SHA=b50dc50ec7f41d58b115a6b685d4d1315ba3c797bd3aa0f49213f2703cb82388
DXVK_FILE=dxvk-macOS-async-v1.10.3-20230507-repack-builtin.tar.gz
DXVK_URL=https://github.com/Gcenx/DXVK-macOS/releases/download/v1.10.3-20230507-repack/$DXVK_FILE
DXVK_SHA=810b1e5caf8ce975b784fae866a130ad23fa0ea233b0e5609cbc4a45f3ef6f00
VERSION="wine-stable 11.0_1, dxvk-macOS 1.10.3"

APP="/Applications/Windows Programs.app"
HANDOFF_APP="/Applications/Open on Windows.app"
LSREGISTER=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister

if [[ "$1" == --remove ]]; then
    stage "Removing Windows programs"
    [[ -d "$APP" ]] && $LSREGISTER -u "$APP" 2>/dev/null
    [[ -d "$HANDOFF_APP" ]] && $LSREGISTER -u "$HANDOFF_APP" 2>/dev/null
    sudo rm -rf "$APP" "$HANDOFF_APP"
    echo "OK removed"
    exit 0
fi

cache=~/Library/Caches/Orchard/wine-download
mkdir -p "$cache"
fetch() {   # file url sha
    local f="$cache/$1"
    if [[ ! -f "$f" || "$(shasum -a 256 "$f" | cut -d' ' -f1)" != "$3" ]]; then
        stage "Downloading $1"
        rm -f "$f"
        curl -fsSL --retry 3 -o "$f.part" "$2" || fail "Couldn't download $1"
        mv "$f.part" "$f"
    fi
    [[ "$(shasum -a 256 "$f" | cut -d' ' -f1)" == "$3" ]] || { rm -f "$f"; fail "$1 isn't the expected file (SHA-256 mismatch)"; }
}
fetch $WINE_FILE $WINE_URL $WINE_SHA
fetch $DXVK_FILE $DXVK_URL $DXVK_SHA

work=$(mktemp -d /tmp/orchard-wine.XXXXXX)
trap 'rm -rf "$work"' EXIT
stage "Unpacking Wine"
mkdir -p "$work/wine" "$work/dxvk"
tar -xJf "$cache/$WINE_FILE" -C "$work/wine" || fail "Couldn't unpack Wine"
tar -xzf "$cache/$DXVK_FILE" -C "$work/dxvk" || fail "Couldn't unpack DXVK"
wine_res=("$work"/wine/*.app/Contents/Resources/wine)
[[ -x "$wine_res[1]/bin/wine" ]] || fail "The Wine download has an unexpected layout"
dxvk=("$work"/dxvk/*/x86_64-windows)
[[ -f "$dxvk[1]/d3d11.dll" ]] || fail "The DXVK download has an unexpected layout"
for a in x86_64-windows i386-windows; do
    for f in d3d11 d3d10core; do
        cp "$wine_res[1]/lib/wine/$a/$f.dll" "$wine_res[1]/lib/wine/$a/$f.dll.wined3d"   # Wine's own, kept
        cp "${dxvk[1]:h}/$a/$f.dll" "$wine_res[1]/lib/wine/$a/$f.dll"
    done
done

# ---- the runner both apps call (also usable from Terminal)
cat > "$work/orchard-wine-run" <<'RUN'
#!/bin/zsh
# Runs Windows programs with the Wine in this app.
#   orchard-wine-run <file> [arguments]   run an .exe, install an .msi, run a .bat/.cmd or a .lnk
#   orchard-wine-run --init               set up C: (once; opening a file does it too)
#   orchard-wine-run --list               the installed programs (Start menu entries), one a line
#   orchard-wine-run --start-menu <name>  run one of those
#   orchard-wine-run --check <file>       "anticheat <names>" when the program's folder has an
#                                         anti-cheat system only real Windows runs, else nothing
#   orchard-wine-run --windows <file>     hand the file to Orchard on Windows (it asks there)
setopt NULL_GLOB
here=${0:A:h}
export PATH="$here/wine/bin:$PATH"
export WINEPREFIX="$HOME/Library/Application Support/Orchard/Windows"
export WINEDEBUG=-all MVK_CONFIG_LOG_LEVEL=0 DXVK_LOG_LEVEL=none
export WINE_D3D_CONFIG="renderer=vulkan"   # Direct3D 9 on the GPU through MoltenVK, not OpenGL
export DXVK_STATE_CACHE_PATH="$HOME/Library/Caches/Orchard/dxvk"
log="$HOME/Library/Logs/Orchard/windows-programs.log"
mkdir -p "${log:h}" "$DXVK_STATE_CACHE_PATH"

init() {
    [[ -f "$WINEPREFIX/system.reg" ]] && return 0
    mkdir -p "$WINEPREFIX"
    echo "$(date '+%F %T') setting up C:" >> "$log"
    wineboot --init >> "$log" 2>&1
}

menus() {
    local d
    for d in "$WINEPREFIX/drive_c/ProgramData/Microsoft/Windows/Start Menu/Programs" \
             "$WINEPREFIX"/drive_c/users/*/AppData/Roaming/Microsoft/Windows/"Start Menu"/Programs; do
        [[ -d "$d" ]] && (cd "$d" && find . -name '*.lnk' ! -iname '*uninstall*' | sed 's|^\./||; s|\.lnk$||')
    done | sort -u
}

run() {   # file [args]: started, not waited for
    local f="$1"; shift
    init
    echo "$(date '+%F %T') open $f" >> "$log"
    case "${f:e:l}" in
        msi) nohup wine msiexec /i "$f" "$@" >> "$log" 2>&1 & ;;
        bat|cmd) nohup wine cmd /c "$(winepath -w "$f")" "$@" >> "$log" 2>&1 & ;;
        *) (cd "${f:h}" && nohup wine start /unix "$f" "$@" >> "$log" 2>&1 &) ;;
    esac
}

case "$1" in
    --init) init ;;
    --list) menus ;;
    --start-menu)
        for d in "$WINEPREFIX/drive_c/ProgramData/Microsoft/Windows/Start Menu/Programs" \
                 "$WINEPREFIX"/drive_c/users/*/AppData/Roaming/Microsoft/Windows/"Start Menu"/Programs; do
            [[ -f "$d/$2.lnk" ]] && { run "$d/$2.lnk"; exit 0; }
        done
        exit 1 ;;
    --check)
        dir=${2:A:h}; found=()
        for name in EasyAntiCheat EasyAntiCheat_EOS BattlEye Vanguard vgc FACEIT nProtect GameGuard XIGNCODE Ricochet \
                    PunkBuster EAAntiCheat mhyprot2.sys; do
            [[ -e "$dir/$name" || -e "$dir/${name}.exe" || -e "$dir/../$name" ]] && found+=($name)
        done
        (( $#found )) && echo "anticheat ${(j:, :)found}"
        exit 0 ;;
    --windows)
        [[ -f "$2" ]] || exit 1
        spool="$HOME/Library/Caches/Orchard/handoff"; mkdir -p "$spool"
        id=$(uuidgen | tr -d '-' | tr 'A-Z' 'a-z' | cut -c1-24)
        ln "$2" "$spool/$id.bin" 2>/dev/null || cp "$2" "$spool/$id.bin" || exit 1
        # The name, then the file: the reporter sends a request only once both are there.
        print -r -- "${2:t}" > "$spool/$id.name"
        echo "$(date '+%F %T') to Windows: $2 ($id)" >> "$log" ;;
    "") exit 2 ;;
    *) run "$@" ;;
esac
RUN
chmod 755 "$work/orchard-wine-run"

# ---- the apps: AppleScript applets (osacompile ships with macOS; a fresh runtime has no compiler)
cat > "$work/programs.applescript" <<'AS'
property appTitle : "Windows Programs"
on runner()
	return quoted form of (POSIX path of (path to me) & "Contents/Resources/orchard-wine-run")
end runner
on run
	set progs to paragraphs of (do shell script runner() & " --list")
	if progs is {} then
		display dialog "No Windows programs are installed yet." & return & return & "Open a Windows program or installer (.exe or .msi) in Finder to run or install it." buttons {"OK"} default button 1 with title appTitle
		return
	end if
	set pick to choose from list progs with title appTitle with prompt "Run a Windows program:" OK button name "Run"
	if pick is false then return
	do shell script runner() & " --start-menu " & quoted form of (item 1 of pick) & " > /dev/null 2>&1"
end run
on open theFiles
	repeat with f in theFiles
		set p to POSIX path of f
		set check to do shell script runner() & " --check " & quoted form of p
		set whereTo to "mac"
		if check starts with "anticheat" then
			set systems to text 11 thru -1 of check
			set answer to button returned of (display dialog "This game uses anti-cheat (" & systems & "), which only works on real Windows: in macOS it won't start or play online." & return & return & "Open it on Windows instead? Orchard asks you there before running it." buttons {"Cancel", "Try in macOS", "Open on Windows"} default button 3 cancel button 1 with title appTitle with icon caution)
			if answer is "Open on Windows" then set whereTo to "windows"
		end if
		if whereTo is "windows" then
			do shell script runner() & " --windows " & quoted form of p
			display notification "Orchard asks on Windows before running it." with title "Sent to Windows"
		else
			do shell script runner() & " " & quoted form of p & " > /dev/null 2>&1"
		end if
	end repeat
end open
AS
cat > "$work/handoff.applescript" <<'AS'
on runner()
	return quoted form of "/Applications/Windows Programs.app/Contents/Resources/orchard-wine-run"
end runner
on run
	display dialog "Open a Windows program or installer with this app (right-click it in Finder, then Open With) to run it on your PC instead of in macOS. Orchard asks on Windows before running it." buttons {"OK"} default button 1 with title "Open on Windows"
end run
on open theFiles
	repeat with f in theFiles
		do shell script runner() & " --windows " & quoted form of (POSIX path of f)
	end repeat
	display notification "Orchard asks on Windows before running it." with title "Sent to Windows"
end open
AS

stage "Building the apps"
osacompile -o "$work/Windows Programs.app" "$work/programs.applescript" || fail "Couldn't build Windows Programs.app"
osacompile -o "$work/Open on Windows.app" "$work/handoff.applescript" || fail "Couldn't build Open on Windows.app"
mv "$work/orchard-wine-run" "$work/Windows Programs.app/Contents/Resources/"
ditto "$wine_res[1]" "$work/Windows Programs.app/Contents/Resources/wine"

# What Finder opens with them: .exe/.msi/.bat/.cmd/.lnk (types declared here too, in case macOS
# doesn't know them); "Windows Programs" is the default, "Open on Windows" an alternative.
types() {   # plist rank
    local p="$1" rank="$2" pb=/usr/libexec/PlistBuddy i=0 t
    $pb -c "Delete :CFBundleDocumentTypes" "$p" 2>/dev/null
    $pb -c "Add :CFBundleDocumentTypes array" "$p"
    $pb -c "Add :CFBundleDocumentTypes:0 dict" "$p"
    $pb -c "Add :CFBundleDocumentTypes:0:CFBundleTypeName string 'Windows program'" "$p"
    $pb -c "Add :CFBundleDocumentTypes:0:CFBundleTypeRole string Viewer" "$p"
    $pb -c "Add :CFBundleDocumentTypes:0:LSHandlerRank string $rank" "$p"
    $pb -c "Add :CFBundleDocumentTypes:0:LSItemContentTypes array" "$p"
    for t in com.microsoft.windows-executable com.orchard.windows-installer com.orchard.windows-batch com.orchard.windows-shortcut; do
        $pb -c "Add :CFBundleDocumentTypes:0:LSItemContentTypes:$i string $t" "$p"; (( i++ ))
    done
    $pb -c "Delete :UTImportedTypeDeclarations" "$p" 2>/dev/null
    $pb -c "Add :UTImportedTypeDeclarations array" "$p"
    i=0
    for spec in "com.microsoft.windows-executable exe Windows program" "com.orchard.windows-installer msi Windows installer" \
                "com.orchard.windows-batch bat,cmd Windows batch file" "com.orchard.windows-shortcut lnk Windows shortcut"; do
        local id=${spec%% *} rest=${spec#* }; local exts=${rest%% *} desc=${rest#* }
        $pb -c "Add :UTImportedTypeDeclarations:$i dict" "$p"
        $pb -c "Add :UTImportedTypeDeclarations:$i:UTTypeIdentifier string $id" "$p"
        $pb -c "Add :UTImportedTypeDeclarations:$i:UTTypeDescription string '$desc'" "$p"
        $pb -c "Add :UTImportedTypeDeclarations:$i:UTTypeConformsTo array" "$p"
        $pb -c "Add :UTImportedTypeDeclarations:$i:UTTypeConformsTo:0 string public.data" "$p"
        $pb -c "Add :UTImportedTypeDeclarations:$i:UTTypeTagSpecification dict" "$p"
        $pb -c "Add :UTImportedTypeDeclarations:$i:UTTypeTagSpecification:public.filename-extension array" "$p"
        local k=0
        for e in ${(s:,:)exts}; do $pb -c "Add :UTImportedTypeDeclarations:$i:UTTypeTagSpecification:public.filename-extension:$k string $e" "$p"; (( k++ )); done
        (( i++ ))
    done
}
ident() { /usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier $2" "$1" 2>/dev/null || /usr/libexec/PlistBuddy -c "Add :CFBundleIdentifier string $2" "$1"; }
P="$work/Windows Programs.app/Contents/Info.plist"; H="$work/Open on Windows.app/Contents/Info.plist"
ident "$P" com.orchard.windows-programs; ident "$H" com.orchard.open-on-windows
/usr/libexec/PlistBuddy -c "Add :OrchardWineVersion string '$VERSION'" "$P"
# macOS asks once per protected folder (Downloads, Desktop, Documents ...) before a program there
# can be read; the program starts as soon as the user allows it. These say why, in that prompt.
usage() {   # key text
    /usr/libexec/PlistBuddy -c "Set :$1 '$2'" "$P" 2>/dev/null || /usr/libexec/PlistBuddy -c "Add :$1 string '$2'" "$P"
}
usage NSDownloadsFolderUsageDescription "Windows programs you open from Downloads run from there, and can save files there."
usage NSDesktopFolderUsageDescription "Windows programs you open from the Desktop run from there, and can save files there."
usage NSDocumentsFolderUsageDescription "Windows programs you open from Documents run from there, and can save files there."
usage NSRemovableVolumesUsageDescription "Windows programs you open from a removable disk run from there."
usage NSNetworkVolumesUsageDescription "Windows programs you open from a network disk run from there."
types "$P" Owner
types "$H" Alternate
codesign --force --deep --sign - "$work/Windows Programs.app" >/dev/null 2>&1 || fail "Couldn't sign Windows Programs.app"
codesign --force --sign - "$work/Open on Windows.app" >/dev/null 2>&1 || fail "Couldn't sign Open on Windows.app"

stage "Installing the apps"
sudo rm -rf "$APP" "$HANDOFF_APP"
sudo ditto "$work/Windows Programs.app" "$APP" && sudo ditto "$work/Open on Windows.app" "$HANDOFF_APP" || fail "Couldn't install the apps"
sudo chown -R "$(id -un)" "$APP" "$HANDOFF_APP"
$LSREGISTER -f "$APP" "$HANDOFF_APP"

stage "Setting up Windows' C: drive"
# In the logged-in session: Wine's first start talks to the window server.
if [[ "$(stat -f %Su /dev/console)" == "$(id -un)" ]]; then
    sudo -n launchctl asuser "$(id -u)" sudo -n -u "$(id -un)" "$APP/Contents/Resources/orchard-wine-run" --init
else
    "$APP/Contents/Resources/orchard-wine-run" --init
fi
echo "OK $VERSION"
