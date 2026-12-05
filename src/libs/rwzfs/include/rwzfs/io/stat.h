#pragma once

#include <sys/stat.h>

namespace rwz::posix {

#if defined(_WIN32)
// stat for Windows: the archive-aware status of a path, in the struct stat
// fields callers read (mode, size, modification time). Returns 0, or -1 with
// errno set. On POSIX, posix.h declares stat (the same call).
int stat(const char* path, struct stat* buf);
#endif

} // namespace rwz::posix
