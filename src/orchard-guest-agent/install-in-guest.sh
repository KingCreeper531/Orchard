#!/bin/bash
# Orchard Zero-Touch Guest Bootstrapper
# 1. Mounts Windows W:\ (F:\Orchard\fs) natively at /Volumes/Orchard (smb://10.0.2.2/qemu)
# 2. Creates ~/Orchard symlink and auto-mount LaunchAgent (com.orchard.mount)
# 3. Compiles and registers orchard-guest-agent (rootless windows + clipboard + input)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

echo "==> [1/3] Mounting Windows Orchard Drive (W:\ <-> /Volumes/Orchard)..."
sudo mkdir -p /Volumes/Orchard
mount_smbfs -N //guest@10.0.2.2/qemu /Volumes/Orchard 2>/dev/null || true
ln -sfn /Volumes/Orchard "$HOME/Orchard"

mkdir -p "$HOME/Library/LaunchAgents"
cat > "$HOME/Library/LaunchAgents/com.orchard.mount.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key><string>com.orchard.mount</string>
    <key>ProgramArguments</key>
    <array>
        <string>/bin/sh</string>
        <string>-c</string>
        <string>mkdir -p /Volumes/Orchard && mount_smbfs -N //guest@10.0.2.2/qemu /Volumes/Orchard</string>
    </array>
    <key>RunAtLoad</key><true/>
</dict>
</plist>
EOF
launchctl load -w "$HOME/Library/LaunchAgents/com.orchard.mount.plist" 2>/dev/null || true

echo "==> [2/3] Building orchard-guest-agent..."
clang -O2 -Wall -fobjc-arc "$SCRIPT_DIR/orchard_guest_agent.m" \
    -o /tmp/orchard-guest-agent \
    -framework Foundation -framework AppKit -framework CoreGraphics

sudo mkdir -p /usr/local/bin
sudo mv /tmp/orchard-guest-agent /usr/local/bin/orchard-guest-agent
sudo chmod +x /usr/local/bin/orchard-guest-agent

echo "==> [3/3] Registering LaunchAgent (com.orchard.guestagent)..."
cp "$SCRIPT_DIR/com.orchard.guestagent.plist" "$HOME/Library/LaunchAgents/com.orchard.guestagent.plist"
launchctl unload "$HOME/Library/LaunchAgents/com.orchard.guestagent.plist" 2>/dev/null || true
# Its names before the rename.
for old in com.wsm.guestagent com.wsm.mount; do
    launchctl unload "$HOME/Library/LaunchAgents/$old.plist" 2>/dev/null
    rm -f "$HOME/Library/LaunchAgents/$old.plist"
done
sudo rm -f /usr/local/bin/wsm-guest-agent
launchctl load -w "$HOME/Library/LaunchAgents/com.orchard.guestagent.plist"

echo "==> Orchard Guest integration complete! Windows W:\ is live at /Volumes/Orchard and ~/Orchard."
