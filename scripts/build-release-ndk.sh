#!/usr/bin/env bash
# Builds daijin and rurima with the Android NDK. libcap and libseccomp are
# cross-compiled from the vendored sources under third_party/, then a Termux
# .deb package is assembled.
#
# Usage: scripts/build-release-ndk.sh <termux-arch> <android-abi>
#   e.g. scripts/build-release-ndk.sh aarch64 arm64-v8a
set -euo pipefail

if [ "$#" -lt 2 ]; then
  echo "usage: $0 <termux-arch> <android-abi>" >&2
  exit 1
fi

TERMUX_ARCH="$1"
ANDROID_ABI="$2"
API_LEVEL=24

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

case "$TERMUX_ARCH" in
  aarch64)
    ANDROID_TRIPLE="aarch64-linux-android"
    ;;
  x86_64)
    ANDROID_TRIPLE="x86_64-linux-android"
    ;;
  *)
    echo "error: unsupported architecture: $TERMUX_ARCH" >&2
    exit 1
    ;;
esac

find_ndk() {
  local candidate
  for candidate in "${ANDROID_NDK_LATEST_HOME:-}" "${ANDROID_NDK_HOME:-}" \
                   "${ANDROID_NDK_ROOT:-}" "${ANDROID_NDK:-}"; do
    if [ -n "$candidate" ] && [ -f "$candidate/build/cmake/android.toolchain.cmake" ]; then
      echo "$candidate"
      return 0
    fi
  done
  for candidate in $(ls -d /usr/local/lib/android/sdk/ndk/* 2>/dev/null | sort -V | tail -1); do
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

TOOLCHAIN_DIR="$(find "$NDK/toolchains/llvm/prebuilt" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
if [ -z "$TOOLCHAIN_DIR" ]; then
  echo "error: NDK LLVM toolchain not found" >&2
  exit 1
fi

CC="$TOOLCHAIN_DIR/bin/${ANDROID_TRIPLE}${API_LEVEL}-clang"
AR="$TOOLCHAIN_DIR/bin/llvm-ar"
RANLIB="$TOOLCHAIN_DIR/bin/llvm-ranlib"
STRIP="$TOOLCHAIN_DIR/bin/llvm-strip"
OBJCOPY="$TOOLCHAIN_DIR/bin/llvm-objcopy"
for tool in "$CC" "$AR" "$RANLIB" "$STRIP" "$OBJCOPY"; do
  if [ ! -x "$tool" ]; then
    echo "error: missing NDK tool: $tool" >&2
    exit 1
  fi
done

WORK_DIR="$ROOT_DIR/build-ndk-$TERMUX_ARCH"
DEPS_DIR="$WORK_DIR/deps"
STAGE_DIR="$ROOT_DIR/build-deb-$TERMUX_ARCH"
rm -rf "$WORK_DIR" "$STAGE_DIR"
cleanup() {
  rm -rf "$WORK_DIR" "$STAGE_DIR"
}
trap cleanup EXIT

mkdir -p "$WORK_DIR"

# Work on copies so the third_party sources stay clean.
cp -a "$ROOT_DIR/third_party/libcap" "$WORK_DIR/libcap"
cp -a "$ROOT_DIR/third_party/libseccomp" "$WORK_DIR/libseccomp"
cp -a "$ROOT_DIR/third_party/libandroid-shmem" "$WORK_DIR/libandroid-shmem"
cp -a "$ROOT_DIR/third_party/talloc" "$WORK_DIR/talloc"
cp -a "$ROOT_DIR/third_party/proot" "$WORK_DIR/proot"
cp -a "$ROOT_DIR/third_party/rurima" "$WORK_DIR/rurima"
# Bionic's libc already provides pthread; the NDK does not ship libpthread.
sed -i '/^[[:space:]]*pthread[[:space:]]*$/d' "$WORK_DIR/rurima/CMakeLists.txt"

# libandroid-shmem is linked statically into proot, so proot also needs
# libandroid and liblog for the shmem helpers.
sed -i '/-landroid-shmem/s/$/ -llog -landroid/' "$WORK_DIR/proot/src/GNUmakefile"

PROOT_VERSION="$(git -C "$ROOT_DIR/third_party/proot" describe --tags --always 2>/dev/null || true)"
PROOT_VERSION="${PROOT_VERSION:-unknown}"

echo "Building libcap..."
make -C "$WORK_DIR/libcap/libcap" -j"$(nproc)" \
  CC="$CC" AR="$AR" RANLIB="$RANLIB" OBJCOPY="$OBJCOPY" \
  BUILD_CC=gcc \
  GOLANG=no PTHREADS=no PAM_CAP=no SHARED=no DYNAMIC=no USE_GPERF=no \
  prefix="$DEPS_DIR" lib=lib install

echo "Building libseccomp..."
(
  cd "$WORK_DIR/libseccomp"
  ./autogen.sh
  ./configure --host="$ANDROID_TRIPLE" --prefix="$DEPS_DIR" \
    --disable-shared --enable-static \
    CC="$CC" AR="$AR" RANLIB="$RANLIB" STRIP="$STRIP" \
    CFLAGS="-O2 -fPIC"
  make -j"$(nproc)"
  make install
)


echo "Building libandroid-shmem..."
make -C "$WORK_DIR/libandroid-shmem" -j"$(nproc)" \
  CC="$CC" AR="$AR" libandroid-shmem.a
install -D -m 0644 "$WORK_DIR/libandroid-shmem/libandroid-shmem.a" \
  "$DEPS_DIR/lib/libandroid-shmem.a"
install -D -m 0644 "$WORK_DIR/libandroid-shmem/shm.h" \
  "$DEPS_DIR/include/sys/shm.h"

echo "Building talloc..."
(
  cd "$WORK_DIR/talloc"
  cp "$ROOT_DIR/scripts/talloc-cross-answers.txt" cross-answers.txt
  CC="$CC" AR="$AR" RANLIB="$RANLIB" \
    ./configure --prefix="$DEPS_DIR" --disable-rpath --disable-python \
      --cross-compile --cross-answers=cross-answers.txt
  make -j"$(nproc)"
  make install
  rm -f "$DEPS_DIR/lib/libtalloc.a"
  "$AR" rcu "$DEPS_DIR/lib/libtalloc.a" bin/default/talloc*.o
  for replace_object in bin/default/lib/replace/replace.c.*.o; do
    if [ -f "$replace_object" ]; then
      "$AR" rcu "$DEPS_DIR/lib/libtalloc.a" "$replace_object"
      break
    fi
  done
  "$RANLIB" "$DEPS_DIR/lib/libtalloc.a"
  rm -f "$DEPS_DIR"/lib/libtalloc.so*
)

echo "Building proot..."
PROOT_MAKE_ARGS=()
if [ "$TERMUX_ARCH" = "x86_64" ]; then
  if ! printf 'int main(void){return 0;}\n' | \
      "$CC" -m32 -x c -c -o /dev/null - >/dev/null 2>&1; then
    echo "warning: NDK cannot target 32-bit x86; skipping proot's 32-bit loader"
    PROOT_MAKE_ARGS+=("HAS_LOADER_32BIT=")
  fi
fi
(
  cd "$WORK_DIR/proot"
  env CC="$CC" AR="$AR" RANLIB="$RANLIB" STRIP="$STRIP" OBJCOPY="$OBJCOPY" \
    CPPFLAGS="-I$DEPS_DIR/include -DARG_MAX=131072 -DVERSION=\\\"$PROOT_VERSION\\\"" \
    LDFLAGS="-L$DEPS_DIR/lib" \
    make -C src -j"$(nproc)" \
      "${PROOT_MAKE_ARGS[@]}" \
      PROOT_WITH_LIBANDROID_SHMEM=true \
      PROOT_UNBUNDLE_LOADER="/data/data/com.termux/files/usr/libexec/daijin/proot"
)
if [ ! -x "$WORK_DIR/proot/src/proot" ]; then
  echo "error: proot binary was not built" >&2
  exit 1
fi
if [ ! -f "$WORK_DIR/proot/src/loader/loader" ]; then
  echo "error: proot loader was not built" >&2
  exit 1
fi

echo "Building rurima..."
cmake -S "$WORK_DIR/rurima" -B "$WORK_DIR/rurima-build" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ANDROID_ABI" \
  -DANDROID_PLATFORM="android-$API_LEVEL" \
  -DANDROID_DISABLE_FORMAT_STRING_CHECKS=ON \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="-I$DEPS_DIR/include" \
  -DCAP_LIB="$DEPS_DIR/lib/libcap.a" \
  -DSECCOMP_LIB="$DEPS_DIR/lib/libseccomp.a"
cmake --build "$WORK_DIR/rurima-build" -j"$(nproc)"

echo "Building daijin..."
cmake -S "$ROOT_DIR" -B "$WORK_DIR/daijin" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ANDROID_ABI" \
  -DANDROID_PLATFORM="android-$API_LEVEL" \
  -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$WORK_DIR/daijin" -j"$(nproc)"

# Assemble the Termux package layout.
PREFIX_DIR="$STAGE_DIR/data/data/com.termux/files/usr"
mkdir -p "$STAGE_DIR/DEBIAN" \
  "$PREFIX_DIR/bin" \
  "$PREFIX_DIR/share/daijin/proc" \
  "$PREFIX_DIR/etc"
cp -r dpkg-conf/* "$STAGE_DIR/DEBIAN/"
chmod -R 755 "$STAGE_DIR/DEBIAN"

cp "$WORK_DIR/daijin/daijin" "$PREFIX_DIR/bin/daijin"
cp "$WORK_DIR/rurima-build/rurima" "$PREFIX_DIR/bin/rurima"
cp "$WORK_DIR/proot/src/proot" "$PREFIX_DIR/bin/daijin-proot"
mkdir -p "$PREFIX_DIR/libexec/daijin/proot"
cp "$WORK_DIR/proot/src/loader/loader"   "$PREFIX_DIR/libexec/daijin/proot/loader"
if [ -f "$WORK_DIR/proot/src/loader/loader-m32" ]; then
  cp "$WORK_DIR/proot/src/loader/loader-m32"     "$PREFIX_DIR/libexec/daijin/proot/loader32"
fi
chmod 755 "$PREFIX_DIR/libexec/daijin/proot/"*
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
