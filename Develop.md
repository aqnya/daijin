# Developing guide:
## Tools:
[ruri](https://github.com/Moe-hacker/ruri):Lightweight, User-friendly Linux-container Implementation         
[rurima](https://github.com/Moe-hacker/rurima):Run docker & LXC images without docker or LXC program, without kernel features support, even without root privileges!      
[rootfstool](https://github.com/Moe-hacker/rootfstool):A tool to get linux container rootfs from Lxc-image mirrors         
ruri and rurima are published with the MIT License, and rootfstool is Apache-2.0.      
You can use these tools to make your own container manager, it will be very easy.      
## Why ruri:
ruri is a lightweight and simple container backend.      
ruri is easy to use, you just need to `unset LD_PRELOAD` and run it.      
ruri is more secure than chroot/unshare command.      
ruri is more powerful than chroot/unshare command.       
## C++ implementation:
On the `cpp-refactor` branch daijin's shell orchestration has been rewritten in C++.
The binary is built from `src/cpp` (sources) and `include/` (headers) with CMake:
```
cmake -S . -B build-cpp -DCMAKE_BUILD_TYPE=Release
cmake --build build-cpp
```
`src/share/fixup.sh` remains a shell script because it runs inside the container; it is embedded into the binary at build time and executed during container setup.
The old `proot_start.sh` is replaced by `daijin proot`. All operations are explicit non-interactive commands (see the usage section in `README.md` or run `daijin help`); there is no interactive menu.
Third-party source projects (rurima, rootfstool, proot, libandroid-shmem, talloc, libcap and libseccomp) live under `third_party/`. The command-line interface is implemented with [p-ranav/argparse](https://github.com/p-ranav/argparse) v3.2, vendored under `third_party/argparse/`.
[.github/workflows/release.yml](.github/workflows/release.yml) cross-compiles libcap, libseccomp, rurima, proot and daijin (with libandroid-shmem and talloc) with the Android NDK from those sources, then assembles `aarch64` and `x86_64` `.deb` packages when a release is published (or when manually dispatched) and uploads them to the release. The local `build.sh` still builds the package inside Termux and uses the prebuilt rurima release. Both build paths bundle proot as `$PREFIX/bin/daijin-proot` with its loader under `$PREFIX/libexec/daijin/proot`; daijin prefers this bundled proot. The NDK build also needs `autoconf`, `automake`, `libtool` and `gperf` on the build host.
## How to create a container manually:
### You should install daijin first.
Or you can just modify the source for your project.          
### Use rootfs tool to get the rootfs:
```
rootfstool d -m main -d alpine -v edge
```
this command will download an alpine edge rootfs.      
### Unpack the rootfs to ./test
For ruri:      
```
sudo mkdir test
sudo tar -xvf rootfs.tar.xz -C ./test
```
For proot:       
```
mkdir test
proot --link2symlink -0 tar -xvf rootfs.tar.xz -C ./test
```
### Run the fixup script in container
For ruri:      
```
cp /data/data/com.termux/files/usr/share/daijin/fixup.sh ./test/tmp/
unset LD_PRELOAD
ruri ./test /tmp/fixup.sh
```
For proot:      
You should use `daijin proot` (the replacement for proot_start.sh).
And you should make sure src/share/proc.tar.xz is unpacked to /data/data/com.termux/files/usr/share/daijin/proc/      
```
# daijin proot will automatically mount $PREFIX/tmp to /tmp
cp /data/data/com.termux/files/usr/share/daijin/fixup.sh /data/data/com.termux/files/usr/tmp
daijin proot -r ./test /tmp/fixup.sh
```
### Start the container:
For ruri:      
```
unset LD_PRELOAD
ruri ./test
```
For proot:      
You should use `daijin proot`.
And you should make sure src/share/proc.tar.xz is unpacked to /data/data/com.termux/files/usr/share/daijin/proc/      
```
daijin proot -r ./test
```
Very Simple, as you can see.      

<p align="center">「Shine as you can be」</p>
