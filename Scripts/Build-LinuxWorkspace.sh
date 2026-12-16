#!/usr/bin/env bash
set -euo pipefail

Repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
App="$Repo/Apps/CrossPlatform"
if [[ $(uname -s) != Linux || $(uname -m) != x86_64 ]]; then
    echo 'The Linux workspace currently builds on x86_64 Linux.' >&2
    exit 2
fi

SkipTests=0
for Arg in "$@"; do
    case "$Arg" in
        --package) Package=1 ;;
        --skip-tests) SkipTests=1 ;;
        *) echo 'Usage: bash Scripts/Build-LinuxWorkspace.sh [--package] [--skip-tests]' >&2; exit 2 ;;
    esac
done
Package=${Package:-0}

(
    cd "$App"
    flutter pub get
    flutter analyze --no-pub
    if [[ $SkipTests -eq 0 ]]; then
        flutter test --no-pub
    fi
    flutter build linux --release --no-pub
    if [[ $SkipTests -eq 0 ]]; then
        cmake --build build/linux/x64/release --target lr_check_workspace
    fi
)

Bundle="$App/build/linux/x64/release/bundle"
if [[ ! -x "$Bundle/LanRemote" ]]; then
    echo "Expected Flutter bundle at $Bundle" >&2
    exit 1
fi
# Verify the linked ELF, including --as-needed decisions made after CMake configuration.
Dependencies=$(LC_ALL=C readelf -Wd "$Bundle/LanRemote")
if [[ $Dependencies != *'[libgcc_s.so.1]'*'[libflutter_linux_gtk.so]'* ]]; then
    echo 'Expected libgcc_s before the Flutter engine for C++ exception unwinding.' >&2
    exit 1
fi
printf 'Linux x86_64 bundle: %s\n' "$Bundle"
if [[ $Package -ne 1 ]]; then exit 0; fi

Version=$(sed -nE 's/^version: ([[:digit:]]+\.[[:digit:]]+\.[[:digit:]]+)(\+.*)?$/\1/p' "$App/pubspec.yaml")
if [[ ! "$Version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo 'Could not determine a Debian package version from pubspec.yaml.' >&2
    exit 1
fi

Output="$Repo/dist/linux"
mkdir -p -- "$Output"
Stage=$(mktemp -d "$Output/.lanremote-build-XXXXXX")
trap 'rm -rf -- "$Stage"' EXIT
Layout="$Stage/package"
Doc="$Layout/usr/share/doc/lanremote-viewer"
mkdir -p -- "$Layout/DEBIAN" "$Layout/usr/bin" "$Layout/usr/lib/lanremote-viewer" "$Layout/usr/share/applications" "$Doc"
cp -a -- "$Bundle/." "$Layout/usr/lib/lanremote-viewer/"
install -m 644 "$App/linux/QuickStart.md" "$Doc/QUICKSTART.md"
Sdk=$(dirname -- "$(dirname -- "$(readlink -f "$(command -v flutter)")")")
install -m 644 "$Sdk/LICENSE" "$Doc/Flutter-LICENSE.txt"

cat > "$Layout/DEBIAN/control" <<EOF
Package: lanremote-viewer
Version: $Version
Section: net
Priority: optional
Architecture: amd64
Maintainer: LanRemote
Depends: libgtk-3-0t64, libsecret-1-0, libssl3t64, libstdc++6, libgcc-s1, libgstreamer1.0-0, libgstreamer-plugins-base1.0-0, libgstreamer-plugins-bad1.0-0, gstreamer1.0-gtk3, gstreamer1.0-plugins-base, gstreamer1.0-plugins-good, gstreamer1.0-plugins-bad, gstreamer1.0-nice, gstreamer1.0-libav, libavahi-client3, libavahi-glib1
Recommends: gnome-keyring, fonts-noto-cjk, avahi-daemon
Description: LanRemote LAN remote desktop viewer
 Connects to an authorized device over a private IPv4 network using
 Flutter for the workspace and GStreamer for native video and input.
EOF

cat > "$Layout/usr/bin/lanremote" <<'EOF'
#!/bin/sh
cd /usr/lib/lanremote-viewer
exec ./LanRemote "$@"
EOF
chmod 755 "$Layout/usr/bin/lanremote"
ln -s ../lib/lanremote-viewer/lanremote-terminal-host "$Layout/usr/bin/lanremote-terminal-host"
cat > "$Layout/usr/share/applications/com.lanremote.viewer.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=LanRemote
Comment=Connect to your computers
Exec=lanremote
Icon=computer
Terminal=false
Categories=Network;RemoteAccess;
EOF

Archive="LanRemote-Viewer-$Version-linux-amd64.deb"
dpkg-deb --build --root-owner-group "$Layout" "$Stage/$Archive"
mv -- "$Stage/$Archive" "$Output/$Archive"
(cd "$Output" && sha256sum "$Archive" > "$Archive.sha256")
printf 'Linux amd64 package: %s/%s\n' "$Output" "$Archive"
