<p align="center">「Suzume, doesn't love me...」</p>

# Notice:
As we don't have maintainers for this project, this repo will be public archive.

And, if you have any project that uses our projects, or you want to make your own contribution, feel free to contact moe-hacker@outlook.com

We will keep working on [rurima](https://github.com/RuriOSS/rurima) so that it will finally be a fully replacement for daijin.
# Good news:
But the good news is, with rurima, you can just do `rurima pull hello-world ./test`, and it will automatically print the command to run the container.

And, the only thing you might need is to run fixup.sh to fix the network problem.
# Something might useful:
Currently, the only useful things here are:

[fixup.sh](src/share/fixup.sh) - a script to fixup the network issue in container (embedded into the C++ binary at build time).

`daijin proot` - run a proot container; replaces the old `proot_start.sh`.

# Command line usage:
Daijin uses explicit non-interactive commands; the interactive menu has been removed.
```
daijin install docker <image> <tag> [--backend ruri|proot] [--name NAME]
daijin install lxc <distro> <version> [--backend ruri|proot] [--name NAME]
daijin install rootfstool <mirror> <distro> <version> [--backend ruri|proot] [--name NAME]
daijin list
daijin run <name>
daijin remove <name>
daijin register <name> <path> [--backend ruri|proot]
daijin clean-rootfs
daijin proot -r <dir> [-e "extra args"] [COMMAND...]
```
The default backend is `proot`. The proot binary is embedded into the daijin executable and extracted automatically at runtime. Run `daijin help` for details.

#TODO: dummy files used by proot container are too old.

<p align="center">「意味をいくつ越えれば僕らは辿りつけるのかな</p>
<p align="center">愚かさでいい醜さでいい正しさのその先で君と手を取りたい」</p>
