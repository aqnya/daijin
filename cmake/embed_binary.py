#!/usr/bin/env python3
"""Embed a binary file as a C++ byte array header."""
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: embed_binary.py <input> <output-header>", file=sys.stderr)
        return 1

    data = Path(sys.argv[1]).read_bytes()
    output = Path(sys.argv[2])
    output.parent.mkdir(parents=True, exist_ok=True)

    lines = [
        "#pragma once",
        "#include <cstddef>",
        "namespace daijin {",
        "inline constexpr unsigned char kProotBinary[] = {",
    ]
    for offset in range(0, len(data), 16):
        chunk = data[offset : offset + 16]
        lines.append("    " + ", ".join(f"0x{byte:02x}" for byte in chunk) + ",")
    lines.extend(
        [
            "};",
            f"inline constexpr std::size_t kProotBinarySize = {len(data)};",
            "} // namespace daijin",
            "",
        ]
    )
    output.write_text("\n".join(lines))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
