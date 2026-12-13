#!/bin/sh
# Compile le serveur (binaire universel Apple Silicon + Intel). Il faut les outils Xcode.
set -e
cd "$(dirname "$0")"
for arch in arm64 x86_64; do
  swiftc -O -swift-version 5 -target $arch-apple-macos13.0 *.swift -o stream3ds-$arch
done
lipo -create stream3ds-arm64 stream3ds-x86_64 -output stream3ds-mac
rm stream3ds-arm64 stream3ds-x86_64
codesign --force --sign - stream3ds-mac
