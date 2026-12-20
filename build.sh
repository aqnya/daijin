# Copyright 2024 RuriOSS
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
pkg install -y ndk-multilib-native-static tsu coreutils p7zip gettext tar unzip zip git wget dpkg curl nano proot axel termux-tools util-linux pv gawk clang ndk-sysroot ndk-multilib libc-client-static libcap-static binutils libseccomp-static golang make cmake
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
mkdir -p build/data/data/com.termux/files/usr/lib
# Copy dpkg config file.
cp -r dpkg-conf/* build/DEBIAN/
chmod -R 755 build/DEBIAN
arch=$(dpkg --print-architecture)
# Build the C++ daijin binary.
cmake -S . -B build-cpp -DCMAKE_BUILD_TYPE=Release
cmake --build build-cpp -j"$(nproc)"
cp build-cpp/daijin build/data/data/com.termux/files/usr/bin/daijin
cp build-cpp/sroot build/data/data/com.termux/files/usr/bin/sroot
cp build-cpp/libsroot_shim*.so build/data/data/com.termux/files/usr/lib/
rm -rf build-cpp
# Decompress dummy files of procfs.
tar -xf share/proc.tar.xz -C build/data/data/com.termux/files/usr/share/daijin/proc/
# Copy the in-container fixup script (also embedded into the C++ binary).
cp share/fixup.sh build/data/data/com.termux/files/usr/share/daijin/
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
