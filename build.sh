# Copyright 2024 moe-hacker
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

set -e

# Install dependencies.
export DEBIAN_FRONTEND=noninteractive
printf "\033[1;38;2;254;228;208m"
printf "Install dependencies.\n"
printf "\033[0m"
sleep 1
pkg install -y ndk-multilib-native-static tsu coreutils p7zip gettext tar unzip zip git wget dpkg curl nano python axel termux-tools util-linux pv gawk clang ndk-sysroot ndk-multilib libc-client-static libcap-static binutils libseccomp-static golang make cmake
# Update submodule.
printf "\033[1;38;2;254;228;208m"
printf "Init submodules.\n"
printf "\033[0m"
sleep 1
git submodule update --init
# Start build.
printf "\033[1;38;2;254;228;208m"
printf "Build.\n"
printf "\033[0m"
sleep 1
# Create build dir.
mkdir build
mkdir build/DEBIAN
mkdir -p build/data/data/com.termux/files/usr/bin
mkdir -p build/data/data/com.termux/files/usr/share
mkdir -p build/data/data/com.termux/files/usr/share/daijin/proc/
mkdir -p build/data/data/com.termux/files/usr/etc
# Copy dpkg config file.
cp -r dpkg-conf/* build/DEBIAN/
chmod -R 755 build/DEBIAN
# Download the prebuilt rurima release.
arch=$(dpkg --print-architecture)
case "$arch" in
  aarch64) RURIMA_ASSET="aarch64.tar" ;;
  x86_64) RURIMA_ASSET="x86_64.tar" ;;
  arm) RURIMA_ASSET="armv7.tar" ;;
  i686) RURIMA_ASSET="i386.tar" ;;
  *)
    echo "error: unsupported architecture: $arch" >&2
    exit 1
    ;;
esac
RURIMA_VERSION="${RURIMA_VERSION:-v0.9.2}"
rurima_tmp=$(mktemp -d)
RURIMA_URL="${RURIMA_URL:-https://github.com/RuriOSS/rurima/releases/download/${RURIMA_VERSION}/${RURIMA_ASSET}}"
curl -fL --retry 3 --retry-delay 5 -o "$rurima_tmp/$RURIMA_ASSET" "$RURIMA_URL"
tar -xf "$rurima_tmp/$RURIMA_ASSET" -C "$rurima_tmp"
rurima_bin=$(find -L "$rurima_tmp" -type f -name rurima -print -quit)
if [ -z "$rurima_bin" ]; then
  echo "error: rurima binary not found in $RURIMA_ASSET" >&2
  exit 1
fi
cp "$rurima_bin" build/data/data/com.termux/files/usr/bin/rurima
rm -rf "$rurima_tmp"
cat > build/data/data/com.termux/files/usr/bin/ruri <<'STUB'
#!/data/data/com.termux/files/usr/bin/bash
echo -e "\033[33mruri is built-in in rurima now, please use \033[32mrurima r\033[33m instead\033[0m"
STUB
# Copy rootfstool.
cd third_party/rootfstool
termux-fix-shebang rootfstool
cp rootfstool ../../build/data/data/com.termux/files/usr/bin/
# Return to root dir.
cd ../..
# Build proot from the vendored sources.
PROOT_VERSION="$(git -C third_party/proot describe --tags --always 2>/dev/null || true)"
PROOT_VERSION="${PROOT_VERSION:-unknown}"
talloc_answers="$(pwd)/scripts/talloc-cross-answers.txt"
proot_tmp=$(mktemp -d)
proot_deps="$proot_tmp/deps"
mkdir -p "$proot_deps"
cp -a third_party/libandroid-shmem "$proot_tmp/libandroid-shmem"
cp -a third_party/talloc "$proot_tmp/talloc"
cp -a third_party/proot "$proot_tmp/proot"
make -C "$proot_tmp/libandroid-shmem" -j"$(nproc)" CC=clang AR=ar libandroid-shmem.a
install -D -m 0644 "$proot_tmp/libandroid-shmem/libandroid-shmem.a" \
  "$proot_deps/lib/libandroid-shmem.a"
install -D -m 0644 "$proot_tmp/libandroid-shmem/shm.h" \
  "$proot_deps/include/sys/shm.h"
(
  cd "$proot_tmp/talloc"
  cp "$talloc_answers" cross-answers.txt
  CC=clang AR=ar RANLIB=ranlib ./configure --prefix="$proot_deps" \
    --disable-rpath --disable-python --cross-compile \
    --cross-answers=cross-answers.txt
  make -j"$(nproc)"
  make install
  rm -f "$proot_deps/lib/libtalloc.a"
  ar rcu "$proot_deps/lib/libtalloc.a" bin/default/talloc*.o
  for replace_object in bin/default/lib/replace/replace.c.*.o; do
    if [ -f "$replace_object" ]; then
      ar rcu "$proot_deps/lib/libtalloc.a" "$replace_object"
      break
    fi
  done
  ranlib "$proot_deps/lib/libtalloc.a"
  rm -f "$proot_deps"/lib/libtalloc.so*
)
sed -i '/-landroid-shmem/s/$/ -llog -landroid/' "$proot_tmp/proot/src/GNUmakefile"
proot_extra_args=""
if [ "$arch" = "x86_64" ]; then
  if ! printf 'int main(void){return 0;}\n' | clang -m32 -x c -c -o /dev/null - >/dev/null 2>&1; then
    echo "warning: clang cannot target 32-bit x86; skipping proot's 32-bit loader"
    proot_extra_args="HAS_LOADER_32BIT="
  fi
fi
(
  cd "$proot_tmp/proot"
  env CC=clang AR=ar RANLIB=ranlib STRIP=strip OBJCOPY=objcopy \
    CPPFLAGS="-I$proot_deps/include -DARG_MAX=131072 -DVERSION=\\\"$PROOT_VERSION\\\"" \
    LDFLAGS="-L$proot_deps/lib" \
    make -C src -j"$(nproc)" $proot_extra_args \
      PROOT_WITH_LIBANDROID_SHMEM=true \
      PROOT_UNBUNDLE_LOADER="/data/data/com.termux/files/usr/libexec/daijin/proot"
)
if [ ! -x "$proot_tmp/proot/src/proot" ]; then
  echo "error: proot binary was not built" >&2
  exit 1
fi
cp "$proot_tmp/proot/src/proot" build/data/data/com.termux/files/usr/bin/daijin-proot
mkdir -p build/data/data/com.termux/files/usr/libexec/daijin/proot
cp "$proot_tmp/proot/src/loader/loader" \
  build/data/data/com.termux/files/usr/libexec/daijin/proot/loader
if [ -f "$proot_tmp/proot/src/loader/loader-m32" ]; then
  cp "$proot_tmp/proot/src/loader/loader-m32" \
    build/data/data/com.termux/files/usr/libexec/daijin/proot/loader32
fi
chmod 755 build/data/data/com.termux/files/usr/libexec/daijin/proot/*
rm -rf "$proot_tmp"
# Build the C++ daijin binary.
cmake -S . -B build-cpp -DCMAKE_BUILD_TYPE=Release
cmake --build build-cpp -j"$(nproc)"
cp build-cpp/daijin build/data/data/com.termux/files/usr/bin/daijin
rm -rf build-cpp
# Copy rurima config file.
cp src/rurima.conf build/data/data/com.termux/files/usr/etc/rurima.conf
# Decompress dummy files of procfs.
tar -xf src/share/proc.tar.xz -C build/data/data/com.termux/files/usr/share/daijin/proc/
# Copy the in-container fixup script (also embedded into the C++ binary).
cp src/share/fixup.sh build/data/data/com.termux/files/usr/share/daijin/
# Fix permission.
chmod 777 build/data/data/com.termux/files/usr/bin/*
chmod 777 build/data/data/com.termux/files/usr/share/daijin/*.sh
cd build
# Set build info.
size=$(du -s . | awk '{printf $1}')
sed -i "s/\[size\]/${size}/" DEBIAN/control
sed -i "s/\[arch\]/${arch}/" DEBIAN/control
# Build deb.
dpkg -b . ../daijin-${arch}.deb
# Clean.
cd ..
rm -rf build
# Done.
printf "\033[1;38;2;254;228;208m"
printf "Build done, package: daijin-${arch}.deb\n"
printf "\033[0m"
