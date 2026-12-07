#!/bin/bash
set -euo pipefail
export PATH="/usr/bin:$PATH"
export MSYS=winsymlinks:lnk
script=$(realpath "$1")
base=$(mktemp -d /tmp/orchard-installer-tests.XXXXXXXX)
cleanup() {
    case "$base" in /tmp/orchard-installer-tests.*) rm -rf -- "$base";; *) exit 1;; esac
}
trap cleanup EXIT
mkdir -p "$base/mock"
export PATH="$base/mock:$PATH"
export TEST_ROOT="$base"
cat > "$base/mock/stat" <<'MOCK'
#!/bin/sh
[ "$1" = -f ] || exit 90
case "$2" in
    %z) wc -c < "$3" | tr -d ' ' ;;
    %i) ls -i "$3" | cut -d' ' -f1 ;;
    *) exit 90 ;;
esac
MOCK
cat > "$base/mock/df" <<'MOCK'
#!/bin/sh
# FAST_FREE: free KB of the installer disk (unset: plenty, so the no-copy path is skipped).
printf 'Filesystem 1024-blocks Used Available Capacity Mounted\n/dev/disk2s1 18255872 0 %s 99%% %s\n' "${FAST_FREE:-99999999}" "$2"
MOCK
cat > "$base/mock/installer" <<'MOCK'
#!/bin/sh
echo called >> "$TEST_ROOT/calls"
target=$4
if [ "$target" = "$TEST_ROOT" ]; then
    # No-copy path: the package installs onto its own disk. Apple's postinstall copy fails.
    [ "${FAST_NO_APP:-0}" = 1 ] && exit 1
    app="$target/Applications/Install macOS Tahoe.app"
    mkdir -p "$app/Contents/Resources" "$app/Contents/SharedSupport"
    printf '#!/bin/sh\nexit 0\n' > "$app/Contents/Resources/startosinstall"
    chmod +x "$app/Contents/Resources/startosinstall"
    printf partial > "$app/Contents/SharedSupport/SharedSupport.dmg"
    exit 1
fi
case "$2" in "$target/.orchard-InstallAssistant.pkg") ;; *) echo 'Package must be staged on target APFS first' >&2; exit 91;; esac
cmp "$2" "$TEST_ROOT/Install Assistant.pkg" || exit 92
app="$target/Applications/Install macOS Tahoe.app"
mkdir -p "$app/Contents/Resources" "$app/Contents/SharedSupport"
printf '#!/bin/sh\nexit 0\n' > "$app/Contents/Resources/startosinstall"
chmod +x "$app/Contents/Resources/startosinstall"
if [ "${FAIL_PACKAGE:-0}" = 1 ]; then exit 7; fi
MOCK
cat > "$base/mock/cp" <<'MOCK'
#!/bin/sh
[ "${1:-}" != -c ] || shift
[ ! -e "$TEST_ROOT/legacy-pending" ] || { echo 'Concurrent installer copy' >&2; exit 95; }
if [ "${FAIL_COPY:-0}" = 1 ]; then
    printf partial > "$2"
    exit 8
fi
/usr/bin/cp "$@"
MOCK
chmod +x "$base/mock/"*
cat > "$base/mock/ps" <<'MOCK'
#!/bin/sh
if [ "${WAIT_OLD_COPY:-0}" = 1 ] && [ ! -e "$TEST_ROOT/legacy-signaled" ]; then
    touch "$TEST_ROOT/legacy-signaled" "$TEST_ROOT/legacy-pending"
    printf '/bin/cp -fc %s/Install Assistant.pkg %s/Macintosh HDApplications/Install macOS Tahoe.app/Contents/SharedSupport/SharedSupport.dmg\n' "$TEST_ROOT" "$TEST_ROOT"
else
    rm -f "$TEST_ROOT/legacy-pending"
fi
exit 0
MOCK
cat > "$base/mock/sleep" <<'MOCK'
#!/bin/sh
echo waited >> "$TEST_ROOT/waited"
MOCK
chmod +x "$base/mock/ps" "$base/mock/sleep"
target="$base/Macintosh HD"
package="$base/Install Assistant.pkg"
mkdir -p "$target"
printf 'complete test package contents' > "$package"
app="$target/Applications/Install macOS Tahoe.app"
support="$app/Contents/SharedSupport/SharedSupport.dmg"
marker="$target/Applications/.orchard-install-assistant-incomplete"
sh "$script" "$target" "$package"
cmp "$package" "$support"
[ ! -e "$marker" ]
[ ! -e "${target}Applications" ]
sh "$script" "$target" "$package"
[ "$(wc -l < "$base/calls")" = 1 ]
# A truncated previous copy must be repaired, even with a valid executable.
printf short > "$support"
WAIT_OLD_COPY=1 sh "$script" "$target" "$package"
test "$(cat "$base/waited")" = waited
cmp "$package" "$support"
[ "$(wc -l < "$base/calls")" = 2 ]
# A package failure cannot be hidden by its partially created executable.
touch "$marker"
if FAIL_PACKAGE=1 sh "$script" "$target" "$package"; then echo 'FAIL: package error ignored'; exit 1; fi
[ -e "$marker" ]
[ ! -e "${target}Applications" ]
# Retry must rerun the package while its incomplete marker remains.
sh "$script" "$target" "$package"
[ "$(wc -l < "$base/calls")" = 4 ]
[ ! -e "$marker" ]
printf short > "$support"
if FAIL_COPY=1 sh "$script" "$target" "$package"; then echo 'FAIL: copy error ignored'; exit 1; fi
[ -e "$marker" ]
[ ! -e "$support.orchard-part" ]
[ "$(cat "$support")" = short ]
sh "$script" "$target" "$package"
cmp "$package" "$support"
[ ! -e "$marker" ]
echo "$app" | cmp - /tmp/orchard-installer-app
# No-copy staging on a nearly full installer disk: app beside the package, dmg a hard link.
fast_target="$base/Fresh HD"
mkdir -p "$fast_target"
FAST_FREE=290000 sh "$script" "$fast_target" "$package"
fast_app="$base/Applications/Install macOS Tahoe.app"
[ "$(stat -f %i "$package")" = "$(stat -f %i "$fast_app/Contents/SharedSupport/SharedSupport.dmg")" ]
echo "$fast_app" | cmp - /tmp/orchard-installer-app
[ ! -e "$fast_target/Applications" ]
[ ! -e "${base}Applications" ]
cmp "$package" "$fast_app/Contents/SharedSupport/SharedSupport.dmg"
# No app from the package: falls back to the normal copy onto the target.
rm -rf "$base/Applications"
FAST_FREE=290000 FAST_NO_APP=1 sh "$script" "$fast_target" "$package"
[ ! -e "$base/Applications" ]
cmp "$package" "$fast_target/Applications/Install macOS Tahoe.app/Contents/SharedSupport/SharedSupport.dmg"
echo "$fast_target/Applications/Install macOS Tahoe.app" | cmp - /tmp/orchard-installer-app
rm -f /tmp/orchard-installer-app
echo 'PASS: complete reuse, truncated repair, package failure, interrupted copy, retry, no-copy staging and its fallback'
