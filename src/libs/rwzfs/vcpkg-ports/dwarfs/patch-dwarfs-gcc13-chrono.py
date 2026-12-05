#!/usr/bin/env python3
"""Makes dwarfs's time parsing build with GCC 13.

GCC 13's standard library has no std::chrono::from_stream (GCC 14 added it). dwarfs uses it to parse a time point (for
--set-time and the like). This patch parses the same formats with std::get_time, and converts the fields to a UTC time
point itself, so the result is the same as from_stream's (UTC). Each replacement must match exactly once.
"""
import pathlib
import sys


def patch(path: pathlib.Path, replacements) -> None:
    text = path.read_text(encoding="utf-8")
    for old, new in replacements:
        count = text.count(old)
        if count != 1:
            sys.exit(f"{path.name}: expected exactly one match, found {count}, for:\n{old}")
        text = text.replace(old, new)
    path.write_text(text, encoding="utf-8")


HELPER = """// UTC time point of a broken-down time (days from the civil date, Howard Hinnant's algorithm). Used where
// std::chrono::from_stream is not available.
std::chrono::system_clock::time_point utc_time_point(std::tm const& tm) {
  std::int64_t y = tm.tm_year + 1900;
  unsigned const m = static_cast<unsigned>(tm.tm_mon) + 1;
  unsigned const d = static_cast<unsigned>(tm.tm_mday);
  y -= m <= 2 ? 1 : 0;
  std::int64_t const era = (y >= 0 ? y : y - 399) / 400;
  unsigned const yoe = static_cast<unsigned>(y - era * 400);
  unsigned const doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned const doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  std::int64_t const days = era * 146097 + static_cast<std::int64_t>(doe) - 719468;
  std::int64_t const seconds = days * 86400 + tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
  return std::chrono::system_clock::time_point(std::chrono::seconds(seconds));
}

"""


def main() -> None:
    src = pathlib.Path(sys.argv[1])
    patch(src / "src" / "util.cpp", [
        ("#include <iterator>\n", "#include <iomanip>\n#include <iterator>\n#include <ctime>\n"),
        ("std::chrono::system_clock::time_point parse_time_point(std::string const& str) {\n",
         HELPER + "std::chrono::system_clock::time_point parse_time_point(std::string const& str) {\n"),
        ("#else\n    std::chrono::from_stream(iss, fmt, tp);\n#endif\n",
         "#else\n    std::tm tm{};\n    iss >> std::get_time(&tm, fmt);\n    if (!iss.fail()) {\n      tp = utc_time_point(tm);\n    }\n#endif\n"),
    ])
    print("GCC 13 time parsing patched")


if __name__ == "__main__":
    main()
