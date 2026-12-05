#pragma once

#if defined(_WIN32)

// Win32 handles and structs are passed as opaque pointers so this header
// does not pull in <windows.h> and its macros.
#include <cstdint>

namespace rwz::win32 {

// WIN-01 (3x) CreateFileW. Handle is a HANDLE passed as void*.
[[nodiscard]] void* create_file(const wchar_t* name, std::uint32_t access,
                                std::uint32_t share, void* security,
                                std::uint32_t disposition, std::uint32_t flags,
                                void* template_file);
// WIN-02 (2x) ReadFile
[[nodiscard]] bool read_file(void* handle, void* buf, std::uint32_t count,
                             std::uint32_t* bytes_read, void* overlapped);
// WIN-03 (11x) SetFilePointer
[[nodiscard]] std::uint32_t set_file_pointer(void* handle, std::int32_t distance,
                                             std::int32_t* distance_high,
                                             std::uint32_t method);
// WIN-04 (2x) FindFirstFileW. find_data is a WIN32_FIND_DATAW passed as void*.
[[nodiscard]] void* find_first_file(const wchar_t* pattern, void* find_data);
// WIN-05 (1x) CreateDirectoryW
[[nodiscard]] bool create_directory(const wchar_t* path, void* security);

// Helpers not in the call list: FindNextFileW and FindClose, for handles from
// find_first_file.
[[nodiscard]] bool find_next_file(void* find, void* find_data);
[[nodiscard]] bool find_close(void* find);

// DeleteFileW. On archive paths the file is hidden in the overlay (a whiteout),
// as unlink does. RemoveDirectoryW. On archive paths an empty directory is
// hidden in the overlay; a non-empty one fails with ERROR_DIR_NOT_EMPTY.
[[nodiscard]] bool remove_directory(const wchar_t* path);
[[nodiscard]] bool delete_file(const wchar_t* path);

// CloseHandle for handles returned by create_file.
[[nodiscard]] bool close_handle(void* handle);

// Host paths call the Win32 API. Archive paths: read-only opens of archive files
// return a handle from the archive table, writes copy the file up into the
// overlay, directories and FindFirstFileW lists the merged view of an archive
// directory (archive plus overlay), with "." and "..". Directory handles from
// create_file are ERROR_NOT_SUPPORTED. Failure values follow each Win32 function.

// METADATA-3 (new). Handles: an archive read handle (a table handle) refuses
// writes, sizes, and time changes, and answers reads of its size and times from
// the entry. Overlay and host handles are OS handles and pass through. Paths:
// archive paths resolve through the overlay, as the file calls do; host paths
// pass through.
[[nodiscard]] bool write_file(void* handle, const void* buf, std::uint32_t count,
                              std::uint32_t* written, void* overlapped);
[[nodiscard]] std::uint32_t get_file_size(void* handle, std::uint32_t* high);
[[nodiscard]] bool set_end_of_file(void* handle);
[[nodiscard]] bool get_file_time(void* handle, void* creation, void* access,
                                 void* write);
[[nodiscard]] bool set_file_time(void* handle, const void* creation,
                                 const void* access, const void* write);
[[nodiscard]] std::uint32_t get_file_attributes(const wchar_t* path); // INVALID_FILE_ATTRIBUTES
                                                                      // on failure
[[nodiscard]] bool set_file_attributes(const wchar_t* path, std::uint32_t attributes);
[[nodiscard]] bool path_file_exists(const wchar_t* path);
[[nodiscard]] bool move_file(const wchar_t* from, const wchar_t* to);
[[nodiscard]] bool move_file_ex(const wchar_t* from, const wchar_t* to,
                                std::uint32_t flags);
[[nodiscard]] std::uint32_t get_temp_file_name(const wchar_t* dir,
                                               const wchar_t* prefix,
                                               std::uint32_t unique, wchar_t* out);

// The CRT directory listing (_wfindfirst, _wfindnext, _findclose), over the
// same archive-aware layer as find_first_file. data is a struct _wfinddata_t*;
// the handle is the value _wfindfirst returns. A failure sets errno (ENOENT)
// and returns -1, as the CRT does.
[[nodiscard]] std::intptr_t wfindfirst(const wchar_t* pattern, void* data);
[[nodiscard]] int wfindnext(std::intptr_t handle, void* data);
[[nodiscard]] int findclose(std::intptr_t handle);
// The 64-bit forms (_wfindfirsti64, _wfindnexti64): data is a struct
// _wfinddatai64_t*, with a 64-bit size and times.
[[nodiscard]] std::intptr_t wfindfirsti64(const wchar_t* pattern, void* data);
[[nodiscard]] int wfindnexti64(std::intptr_t handle, void* data);

} // namespace rwz::win32

#endif // defined(_WIN32)
