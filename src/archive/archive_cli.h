// SPDX-License-Identifier: GPL-2.0-or-later

// rwzfs archive actions for DOSBox: --revise-archive, --clear-archive-changes,
// --create-archive, --extract-archive and --check-archive (run and exit), and a
// bare archive argument (mounted, then DOSBox starts inside it). The options
// are parsed by Config (config/config.cpp); this module does the work and logs
// what it does.

#pragma once

#include <optional>
#include <string>

struct CommandLineArguments;

namespace archive_cli {

// The optional date, time and zone of --create-archive <dir> [YYYY-MM-DD
// [HH:MM:SS] [+-TZ]]. Each is recognised on its own, so the command line can
// take them in that order.
bool is_archive_date(const std::string& text); // YYYY-MM-DD
bool is_archive_time(const std::string& text); // HH:MM:SS
bool is_archive_zone(const std::string& text); // +N or -N, whole hours

// True for an archive file name: .dwarfs (canonical) or .dfs, in any case.
bool is_archive_name(const std::string& arg);

// The archive actions. Returns the exit code when an action was given (or the
// options were in error), otherwise nullopt. Call after the primary config is
// written: the overlay location is under the config directory.
std::optional<int> run_archive_actions(const CommandLineArguments& args);

// Mounts the bare archive argument, if there is one, and makes its root the
// working directory. Returns nullopt when DOSBox should continue (mounted, or
// nothing to mount); an exit code when the mount failed.
std::optional<int> mount_archive_argument(const CommandLineArguments& args);

} // namespace archive_cli
