#!/bin/zsh
# Runs inside the macOS runtime when an app was opened but no window came (#155). Says why, as
# one line Orchard shows the user:
#
#   orchard-app-check.sh </Applications/Some.app>
#   -> CHECK <reason> <detail...>
#
# Reasons: running (it runs, maybe a menu bar app or a window still loading), crashed, arm64
# (Apple silicon only), needs-macos (newer macOS than the runtime's), damaged, missing, unknown.
setopt NULL_GLOB
app="$1"
[[ -d "$app" ]] || { echo "CHECK missing $app"; exit 0; }
plist="$app/Contents/Info.plist"
exe_name=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$plist" 2>/dev/null)
exe="$app/Contents/MacOS/$exe_name"
[[ -n "$exe_name" && -f "$exe" ]] || { echo "CHECK damaged no executable in the app"; exit 0; }

if pgrep -f "$app/Contents/MacOS/" >/dev/null 2>&1; then
    agent=$(/usr/libexec/PlistBuddy -c 'Print :LSUIElement' "$plist" 2>/dev/null)
    [[ "$agent" == "true" || "$agent" == "1" ]] && { echo "CHECK running menu-bar"; exit 0; }
    echo "CHECK running window"; exit 0
fi

# file(1), not lipo: lipo is a Command Line Tools shim a fresh runtime doesn't have, so this
# check found nothing there (and could pop up the tools installer).
archs=$(file -bL "$exe" 2>/dev/null | grep -oE 'x86_64h?|arm64e?|i386' | sort -u | tr '\n' ' ' | sed 's/ *$//')
if [[ "$archs" == *arm64* && "$archs" != *x86_64* ]]; then echo "CHECK arm64 $archs"; exit 0; fi

need=$(/usr/libexec/PlistBuddy -c 'Print :LSMinimumSystemVersion' "$plist" 2>/dev/null)
have=$(sw_vers -productVersion)
# is-at-least compares numerically and treats 26.1 and 26.1.0 as equal (sort did not). The
# sanity call first: if it didn't load, every app would be "too new" and crashes never reported.
autoload -Uz is-at-least
if [[ -n "$need" && -n "$have" ]] && is-at-least 1 2 2>/dev/null && ! is-at-least "$need" "$have"; then
    echo "CHECK needs-macos $need $have"; exit 0
fi

# A crash report written in the last 3 minutes.
for f in $(ls -t ~/Library/Logs/DiagnosticReports/"$exe_name"*.ips /Library/Logs/DiagnosticReports/"$exe_name"*.ips 2>/dev/null | head -1); do
    age=$(( $(date +%s) - $(stat -f %m "$f") ))
    (( age < 180 )) || continue
    body=$(mktemp /tmp/orchard-ips.XXXXXX)
    tail -n +2 "$f" > "$body"
    kind=$(plutil -extract exception.type raw -o - "$body" 2>/dev/null)
    why=$(plutil -extract termination.indicator raw -o - "$body" 2>/dev/null)
    lib=$(plutil -extract termination.details.0 raw -o - "$body" 2>/dev/null)
    rm -f "$body"
    echo "CHECK crashed ${kind:-crash} ${why} ${lib}" | tr '\n' ' '; echo; exit 0
done

if ! codesign --verify "$app" >/dev/null 2>&1; then echo "CHECK damaged signature"; exit 0; fi
echo "CHECK unknown"
