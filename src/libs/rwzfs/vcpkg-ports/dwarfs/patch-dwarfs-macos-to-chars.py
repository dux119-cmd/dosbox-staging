#!/usr/bin/env python3
"""Makes dwarfs's JSON writer build on macOS with a 12.0 deployment target.

std::to_chars for floating-point values is unavailable before macOS 13.3, and this build targets 12.0. The JSON writer
formats doubles with it. This patch formats floating-point values with fmt instead, which produces the same shortest
round-trip text. Integers keep std::to_chars. Each replacement must match exactly once.

usage: patch-dwarfs-macos-to-chars.py <dwarfs-source-dir>
"""
import pathlib
import sys

OLD_INCLUDE = "#include <charconv>\n"
NEW_INCLUDE = "#include <charconv>\n#include <fmt/format.h>\n"

OLD_CALL = "  auto const res = std::to_chars(first, last, v);\n"
NEW_CALL = """  // macOS 12 lacks std::to_chars for floating point (this build targets 12.0): fmt gives the same shortest text.
  auto const res = [&] {
    if constexpr (std::is_floating_point_v<decltype(v)>) {
      auto const out = fmt::format_to_n(first, buf.size(), "{}", v);
      return out.size > buf.size() ? std::to_chars_result{last, std::errc::value_too_large}
                                   : std::to_chars_result{out.out, std::errc{}};
    } else {
      return std::to_chars(first, last, v);
    }
  }();
"""


def main() -> None:
    path = pathlib.Path(sys.argv[1]) / "src" / "thrift_lite" / "json_writer.cpp"
    text = path.read_text(encoding="utf-8")
    for old, new in [(OLD_INCLUDE, NEW_INCLUDE), (OLD_CALL, NEW_CALL)]:
        count = text.count(old)
        if count != 1:
            sys.exit(f"{path.name}: expected exactly one match, found {count}, for:\n{old}")
        text = text.replace(old, new)
    path.write_text(text, encoding="utf-8")
    print("macOS to_chars patched")


if __name__ == "__main__":
    main()
