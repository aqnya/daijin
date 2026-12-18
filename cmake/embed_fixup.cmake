# Generates a C++ header embedding the in-container fixup script.
# Invoked as:
#   cmake -DFIXUP_SOURCE=<path> -DFIXUP_HEADER=<path> -P embed_fixup.cmake
file(READ "${FIXUP_SOURCE}" content)
file(WRITE "${FIXUP_HEADER}"
"#pragma once

namespace daijin {
inline constexpr char kFixupScript[] = R\"DAIJIN_FIXUP(${content})DAIJIN_FIXUP\";
} // namespace daijin
")
