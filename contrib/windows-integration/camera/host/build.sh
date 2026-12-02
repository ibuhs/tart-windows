#!/bin/sh
set -eu
src=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
app=${1:?Specify the output app bundle}
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
xcrun swiftc -O -target arm64-apple-macos14.0 "$src/Frames.swift" "$src/main.swift" -o "$app/Contents/MacOS/TartCamera"
cp "$src/relay.py" "$app/Contents/Resources/relay.py"
cp "$src/Info.plist" "$app/Contents/Info.plist"
/usr/bin/codesign --force --sign - --identifier dev.tart.local.camera "$app"
/usr/bin/codesign --verify --strict "$app"
