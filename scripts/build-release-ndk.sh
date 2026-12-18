#!/usr/bin/env bash
# Builds the C++ daijin with the Android NDK, downloads the prebuilt rurima
# release and assembles a Termux .deb package.
#
# Usage: scripts/build-release-ndk.sh <termux-arch> <android-abi> <rurima-asset>
#   e.g. scripts/build-release-ndk.sh aarch64 arm64-v8a aarch64.tar
set -euo pipefail

if [ "$#" -lt 3 ]; then
  echo "usage: $0 <termux-arch> <android-abi> <rurima-asset>" >&2
  exit 1
fi

TERMUX_ARCH="$1"
ANDROID_ABI="$2"
RURIMA_ASSET="$3"
RURIMA_VERSION="${RURIMA_VERSION:-v0.9.2}"

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

find_ndk() {
  local candidate
  for candidate in "${ANDROID_NDK_HOME:-}" "${ANDROID_NDK_LATEST_HOME:-}" \
                   "${ANDROID_NDK_ROOT:-}" "${ANDROID_NDK:-}"; do
    if [ -n "$candidate" ] && [ -f "$candidate/build/cmake/android.toolchain.cmake" ]; then
      echo "$candidate"
      return 0
    fi
  done
  for candidate in /usr/local/lib/android/sdk/ndk/*; do
    if [ -f "$candidate/build/cmake/android.toolchain.cmake" ]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

NDK="$(find_ndk || true)"
if [ -z "$NDK" ]; then
  echo "error: Android NDK not found; set ANDROID_NDK_HOME" >&2
  exit 1
fi
echo "Using Android NDK: $NDK"

BUILD_DIR="$ROOT_DIR/build-ndk-$TERMUX_ARCH"
STAGE_DIR="$ROOT_DIR/build-deb-$TERMUX_ARCH"
RURIMA_TMP="$(mktemp -d)"
cleanup() {
  rm -rf "$BUILD_DIR" "$STAGE_DIR" "$RURIMA_TMP"
}
trap cleanup EXIT

# Build daijin for Android/Termux using the NDK toolchain.
cmake -S "$ROOT_DIR" -B "$BUILD_DIR" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ANDROID_ABI" \
  -DANDROID_PLATFORM=android-24 \
  -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j"$(nproc)"

# Download and extract the prebuilt rurima release.
RURIMA_URL="${RURIMA_URL:-https://github.com/RuriOSS/rurima/releases/download/${RURIMA_VERSION}/${RURIMA_ASSET}}"
echo "Downloading $RURIMA_URL"
curl -fL --retry 3 --retry-delay 5 -o "$RURIMA_TMP/$RURIMA_ASSET" "$RURIMA_URL"
tar -xf "$RURIMA_TMP/$RURIMA_ASSET" -C "$RURIMA_TMP"
RURIMA_BIN="$(find -L "$RURIMA_TMP" -type f -name rurima -print -quit)"
if [ -z "$RURIMA_BIN" ]; then
  echo "error: rurima binary not found in $RURIMA_ASSET" >&2
  exit 1
fi

# Assemble the Termux package layout.
rm -rf "$STAGE_DIR"
PREFIX_DIR="$STAGE_DIR/data/data/com.termux/files/usr"
mkdir -p "$STAGE_DIR/DEBIAN" \
  "$PREFIX_DIR/bin" \
  "$PREFIX_DIR/share/daijin/proc" \
  "$PREFIX_DIR/etc"
cp -r dpkg-conf/* "$STAGE_DIR/DEBIAN/"
chmod -R 755 "$STAGE_DIR/DEBIAN"

cp "$BUILD_DIR/daijin" "$PREFIX_DIR/bin/daijin"
cp "$RURIMA_BIN" "$PREFIX_DIR/bin/rurima"
cat > "$PREFIX_DIR/bin/ruri" <<'STUB'
#!/data/data/com.termux/files/usr/bin/bash
echo -e "\033[33mruri is built-in in rurima now, please use \033[32mrurima r\033[33m instead\033[0m"
STUB
sed '1s|^#!/usr/bin/env bash|#!/data/data/com.termux/files/usr/bin/bash|' \
  third_party/rootfstool/rootfstool > "$PREFIX_DIR/bin/rootfstool"

cp src/rurima.conf "$PREFIX_DIR/etc/rurima.conf"
tar -xf src/share/proc.tar.xz -C "$PREFIX_DIR/share/daijin/proc/"
cp src/share/fixup.sh "$PREFIX_DIR/share/daijin/fixup.sh"

chmod 777 "$PREFIX_DIR"/bin/*
chmod 777 "$PREFIX_DIR"/share/daijin/*.sh

size="$(du -s "$STAGE_DIR" | awk '{print $1}')"
sed -i "s/\[size\]/${size}/" "$STAGE_DIR/DEBIAN/control"
sed -i "s/\[arch\]/${TERMUX_ARCH}/" "$STAGE_DIR/DEBIAN/control"

mkdir -p "$ROOT_DIR/dist"
dpkg-deb --build "$STAGE_DIR" "$ROOT_DIR/dist/daijin-${TERMUX_ARCH}.deb"
echo "Built $ROOT_DIR/dist/daijin-${TERMUX_ARCH}.deb"
