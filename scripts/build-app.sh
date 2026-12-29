#!/bin/sh
# Builds build/Hexpert.app with SwiftPM.
# Usage: scripts/build-app.sh [release|debug]
# scripts/release sets HEXPERT_VERSION, like 0.1.0, to stamp the bundle.
set -eu
export PATH="$HOME/.cargo/bin:$PATH"
cd "$(dirname "$0")/.."
config=${1:-release}

# Hex's transcription engine ships inside the app. Bump all three together.
hex_version=3.9.1
hex_sha256=5ff121c1438710d85830904ccf0c7100b607acbdca07272166e6235ff250e277
hex_team=5NZ4Q7NXJ4
cua_version=0.87.0
cua_sha256=41ecbd3418a905c92624c11514ace06728181fbd5d5fde3b46d3e68d311a435a
cua_team=YCK386LBJ7

if [ "$config" = release ]; then
  cargo build --release --bin hexpert-decide --bin hexpert-chatgpt &
  rust=target/release
else
  cargo build --bin hexpert-decide --bin hexpert-chatgpt &
  rust=target/debug
fi
rust_build=$!

swift build -c "$config" --product Hexpert
bin=$(swift build -c "$config" --show-bin-path)
wait "$rust_build"

cache=build/cache
zip=$cache/hex-$hex_version-macos-arm64.zip
if ! echo "$hex_sha256  $zip" | shasum -a 256 -c --status 2>/dev/null; then
  mkdir -p "$cache"
  curl -fsSL -o "$zip" "https://github.com/anomalyco/hex/releases/download/v$hex_version/hex-$hex_version-macos-arm64.zip"
  echo "$hex_sha256  $zip" | shasum -a 256 -c --status || { echo "Hex $hex_version doesn't match its pinned checksum" >&2; exit 1; }
fi
hex=$cache/hex-$hex_version
if [ ! -x "$hex/Hex.app/Contents/MacOS/hex" ]; then
  rm -rf "$hex"
  ditto -x -k "$zip" "$hex"
fi
codesign --verify --strict -R="anchor apple generic and certificate leaf[subject.OU] = \"$hex_team\"" "$hex/Hex.app/Contents/MacOS/hex"

cua=cua-driver-rs-$cua_version-darwin-arm64
archive=$cache/$cua.tar.gz
if ! echo "$cua_sha256  $archive" | shasum -a 256 -c --status 2>/dev/null; then
  curl -fsSL -o "$archive" "https://github.com/trycua/cua/releases/download/cua-driver-rs-v$cua_version/$cua.tar.gz"
  echo "$cua_sha256  $archive" | shasum -a 256 -c --status || { echo "Cua Driver $cua_version doesn't match its pinned checksum" >&2; exit 1; }
fi
tar -xzf "$archive" -C "$cache" "$cua/cua-driver" "$cua/LICENSE" "$cua/THIRD_PARTY_NOTICES.md"
codesign --verify --strict -R="anchor apple generic and certificate leaf[subject.OU] = \"$cua_team\"" "$cache/$cua/cua-driver"

app=build/Hexpert.app
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Helpers" "$app/Contents/Resources/Hex" "$app/Contents/Resources/Cua"
cp "$bin/Hexpert" "$app/Contents/MacOS/Hexpert"
cp "$rust/hexpert-decide" "$rust/hexpert-chatgpt" "$app/Contents/Helpers/"
cp "$hex/Hex.app/Contents/MacOS/hex" "$app/Contents/Helpers/hex"
cp "$hex/Hex.app/Contents/Resources/LICENSE" "$hex/Hex.app/Contents/Resources/THIRD_PARTY_NOTICES.md" "$app/Contents/Resources/Hex/"
lipo "$cache/$cua/cua-driver" -thin arm64 -output "$app/Contents/Helpers/cua-driver"
cp "$cache/$cua/LICENSE" "$cache/$cua/THIRD_PARTY_NOTICES.md" "$app/Contents/Resources/Cua/"
cp LICENSE "$app/Contents/Resources/"
scripts/third-party-notices "$app/Contents/Resources/THIRD_PARTY_NOTICES.txt"
cp Support/Icons/*.svg Support/Sounds/*.wav Support/AppIcon.icns "$app/Contents/Resources/"
cp Support/Info.plist "$app/Contents/Info.plist"
if [ -n "${HEXPERT_VERSION:-}" ]; then
  /usr/libexec/PlistBuddy \
    -c "Set :CFBundleShortVersionString $HEXPERT_VERSION" \
    -c "Set :CFBundleVersion $HEXPERT_VERSION" \
    "$app/Contents/Info.plist"
fi
sign_team=${HEXPERT_SIGN_TEAM:-YNNZS92R87}
if [ -n "${HEXPERT_SIGN_IDENTITY:-}" ]; then
  sign_id=$HEXPERT_SIGN_IDENTITY
else
  sign_id=$(security find-identity -v -p codesigning 2>/dev/null | awk -v team="($sign_team)" 'index($0, team) { print $2; exit }')
  sign_id=${sign_id:--}
fi
if [ "$sign_id" = - ]; then
  codesign --force --sign - --identifier dev.donnes.hexpert.engine "$app/Contents/Helpers/hex"
  codesign --force --sign - --identifier dev.donnes.hexpert.computer "$app/Contents/Helpers/cua-driver"
  codesign --force --sign - --identifier dev.donnes.hexpert.decide "$app/Contents/Helpers/hexpert-decide"
  codesign --force --sign - --identifier dev.donnes.hexpert.chatgpt "$app/Contents/Helpers/hexpert-chatgpt"
  codesign --force --sign - --entitlements Support/Hexpert.entitlements "$app"
else
  codesign --force --options runtime --timestamp=none --sign "$sign_id" --identifier dev.donnes.hexpert.engine "$app/Contents/Helpers/hex"
  codesign --force --options runtime --timestamp=none --sign "$sign_id" --identifier dev.donnes.hexpert.computer "$app/Contents/Helpers/cua-driver"
  codesign --force --options runtime --timestamp=none --sign "$sign_id" --identifier dev.donnes.hexpert.decide "$app/Contents/Helpers/hexpert-decide"
  codesign --force --options runtime --timestamp=none --sign "$sign_id" --identifier dev.donnes.hexpert.chatgpt "$app/Contents/Helpers/hexpert-chatgpt"
  codesign --force --options runtime --timestamp=none --sign "$sign_id" --entitlements Support/Hexpert.entitlements "$app"
fi
echo "$PWD/$app"
