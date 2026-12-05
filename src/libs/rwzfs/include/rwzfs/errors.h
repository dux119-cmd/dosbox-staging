#pragma once

#include <string>

#include "rwzfs/archive/create.h"
#include "rwzfs/mount.h"
#include "rwzfs/revise.h"
#include "rwzfs/session.h"

// Human-readable text for each error code. error_to_cstring returns a pointer
// to a static string, valid for the life of the program; error_to_string
// returns the same text as a std::string.
namespace rwz {

[[nodiscard]] const char* error_to_cstring(MountError e) noexcept;
[[nodiscard]] const char* error_to_cstring(revise_error e) noexcept;
[[nodiscard]] const char* error_to_cstring(create_error e) noexcept;
[[nodiscard]] const char* error_to_cstring(clear_error e) noexcept;
[[nodiscard]] const char* error_to_cstring(extract_error e) noexcept;
[[nodiscard]] const char* error_to_cstring(check_error e) noexcept;

[[nodiscard]] std::string error_to_string(MountError e);
[[nodiscard]] std::string error_to_string(revise_error e);
[[nodiscard]] std::string error_to_string(create_error e);
[[nodiscard]] std::string error_to_string(clear_error e);
[[nodiscard]] std::string error_to_string(extract_error e);
[[nodiscard]] std::string error_to_string(check_error e);

} // namespace rwz
