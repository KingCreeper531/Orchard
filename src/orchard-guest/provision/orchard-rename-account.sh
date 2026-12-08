#!/bin/sh
# Renames the Mac account WSM created, "wsm", to "orchard", home folder included.
#
#   sudo sh orchard-rename-account.sh --arm   (Orchard, over SSH, on a Mac set up before the rename)
#     Installs this script as a one-time LaunchDaemon and turns automatic login off, so at the
#     Mac's next start nobody is signed in while the account changes. Nothing changes until then.
#   /Library/Orchard/rename-account.sh        (launchd, as root, at that start)
#     Renames the account, then turns automatic login on again for "orchard" and restarts the
#     login window, which signs in. On any problem the account stays "wsm" and automatic login
#     comes back for it; a failed attempt is retried at the next start, three times at most.
#     After that it is left alone: arming does nothing while /Library/Orchard/rename-gave-up exists.
#   sudo sh orchard-rename-account.sh --rehearse OLD NEW
#     The same rename for a test account nobody is signed in to, now; automatic login untouched.
#
# "wsm" stays a second name of the account and /Users/wsm a hidden link to /Users/orchard, so
# older Orchard builds (which sign in as wsm) and settings that saved the old path keep working.
OLD=wsm
NEW=orchard
REHEARSE=0
if [ "$1" = --rehearse ]; then OLD=$2; NEW=$3; REHEARSE=1; fi
DIR=/Library/Orchard
PLIST=/Library/LaunchDaemons/com.orchard.rename-account.plist
LOG=/var/log/orchard-rename-account.log
PATH=/usr/bin:/bin:/usr/sbin:/sbin
log() { echo "$(date '+%Y-%m-%d %H:%M:%S') $*" >> "$LOG"; }

if [ "$1" = --arm ]; then
    [ "$(id -u)" = 0 ] || { echo "needs root"; exit 1; }
    if [ "$(id -un "$OLD" 2>/dev/null)" != "$OLD" ]; then echo "NOTHING TO RENAME"; exit 0; fi
    [ -f "$DIR/rename-gave-up" ] && { echo "GAVE UP"; exit 0; }
    mkdir -p "$DIR"
    cp "$0" "$DIR/rename-account.sh" && chown root:wheel "$DIR/rename-account.sh" && chmod 755 "$DIR/rename-account.sh" || exit 1
    cat > "$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>com.orchard.rename-account</string>
  <key>ProgramArguments</key><array><string>/bin/sh</string><string>$DIR/rename-account.sh</string></array>
  <key>RunAtLoad</key><true/>
</dict></plist>
EOF
    chown root:wheel "$PLIST" && chmod 644 "$PLIST" || exit 1
    # Remembered for a failed rename; written once, so arming again keeps the original.
    [ -f "$DIR/autologin-before-rename" ] ||
        defaults read /Library/Preferences/com.apple.loginwindow autoLoginUser > "$DIR/autologin-before-rename" 2>/dev/null ||
        echo "$OLD" > "$DIR/autologin-before-rename"
    defaults delete /Library/Preferences/com.apple.loginwindow autoLoginUser 2>/dev/null
    log "armed"
    echo ARMED
    exit 0
fi

# At the Mac's start. $1: the account's name now. $2: keep (try again at the next start) or done.
finish() {
    [ $REHEARSE = 1 ] && { log "rehearsal: $1"; echo "REHEARSAL $1"; exit 0; }
    defaults write /Library/Preferences/com.apple.loginwindow autoLoginUser "$1"
    chmod 644 /Library/Preferences/com.apple.loginwindow.plist
    tries=$(cat "$DIR/rename-tries" 2>/dev/null || echo 0)
    if [ "$2" = keep ] && [ "$tries" -lt 3 ]; then
        echo $((tries + 1)) > "$DIR/rename-tries"
        log "kept for the next start (attempt $((tries + 1)))"
    else
        [ "$2" = keep ] && { : > "$DIR/rename-gave-up"; log "giving up: the account stays $1"; }
        rm -f "$PLIST" "$DIR/rename-tries" "$DIR/autologin-before-rename"
    fi
    # The login window came up without automatic login: started again, it signs in.
    if [ "$(stat -f %Su /dev/console)" = root ]; then
        launchctl kickstart -k system/com.apple.loginwindow 2>/dev/null || pkill -x loginwindow
    fi
    log "automatic login: $1"
    exit 0
}
fail() {
    log "not renamed: $*"
    [ -n "$SUDOERS_NEW" ] && rm -f "$SUDOERS_NEW"
    finish "$(cat "$DIR/autologin-before-rename" 2>/dev/null || echo "$OLD")" keep
}

# Directory services can still be starting this early.
i=0
until dscl . -read /Users/root UniqueID >/dev/null 2>&1; do
    i=$((i + 1)); [ $i -gt 60 ] && fail "directory services not ready"; sleep 1
done

now=$(id -un "$OLD" 2>/dev/null)
[ "$now" = "$NEW" ] && { log "already renamed"; finish "$NEW" done; }
[ "$now" = "$OLD" ] || { log "no account $OLD"; finish "$(cat "$DIR/autologin-before-rename" 2>/dev/null || echo "$NEW")" done; }
uid=$(id -u "$OLD")
home=$(dscl . -read "/Users/$OLD" NFSHomeDirectory | awk '{print $2}')
[ "$home" = "/Users/$OLD" ] && [ -d "$home" ] || fail "home folder is $home"
[ ! -e "/Users/$NEW" ] && [ ! -L "/Users/$NEW" ] || fail "/Users/$NEW exists"
[ -z "$(id -un "$NEW" 2>/dev/null)" ] || fail "an account $NEW exists"
[ $REHEARSE = 1 ] || [ "$(stat -f %Su /dev/console)" = root ] || fail "someone is signed in"
# Orchard may still be ending an SSH session of the account: a minute for it to go. The
# preferences and notification helpers macOS starts for an account stay after its session has
# ended (launchd starts them again when only they are stopped); nobody is signed in, so the
# account's launchd domain is ended.
i=0
while ps -axo uid= | awk -v u="$uid" '$1 == u { found = 1 } END { exit !found }'; do
    i=$((i + 1)); [ $i -gt 60 ] && fail "processes of $OLD are running: $(ps -U "$uid" -o comm= | xargs)"
    [ $i = 10 ] && launchctl bootout "user/$uid" 2>/dev/null
    sleep 1
done

# sudo matches the account's first name: allow the new one before anything changes.
printf '%s ALL=(ALL) NOPASSWD: ALL\n' "$NEW" > "/private/etc/sudoers.d/$NEW"
chown root:wheel "/private/etc/sudoers.d/$NEW"; chmod 440 "/private/etc/sudoers.d/$NEW"
SUDOERS_NEW="/private/etc/sudoers.d/$NEW"
visudo -cf "$SUDOERS_NEW" >/dev/null 2>&1 || fail "sudoers check"

dscl . -change "/Users/$OLD" RecordName "$OLD" "$NEW" || fail "RecordName"
if ! mv "/Users/$OLD" "/Users/$NEW"; then
    dscl . -create "/Users/$NEW" RecordName "$OLD"
    fail "moving the home folder"
fi
dscl . -create "/Users/$NEW" NFSHomeDirectory "/Users/$NEW"
dscl . -append "/Users/$NEW" RecordName "$OLD"
ln -s "/Users/$NEW" "/Users/$OLD" && chflags -h hidden "/Users/$OLD"
for g in admin com.apple.access_ssh; do
    dscl . -read "/Groups/$g" >/dev/null 2>&1 && dseditgroup -o edit -a "$NEW" -t user "$g"
done
MP="/Library/Managed Preferences"
if [ -d "$MP/$OLD" ] && [ ! -e "$MP/$NEW" ]; then mv "$MP/$OLD" "$MP/$NEW" && ln -s "$MP/$NEW" "$MP/$OLD"; fi
[ "$(dscl . -read "/Users/$NEW" RealName 2>/dev/null | tail -n 1 | sed 's/^ *//; s/^RealName: *//')" = WSM ] &&
    dscl . -create "/Users/$NEW" RealName Orchard
log "renamed $OLD to $NEW (uid $uid)"
finish "$NEW" done
