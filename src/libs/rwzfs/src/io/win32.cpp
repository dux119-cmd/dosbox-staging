#include "rwzfs/io/win32.h"

#if defined(_WIN32)

#define NOMINMAX // min and max as functions, not the windows.h macros
#include <windows.h>

#include <io.h>

#include <cerrno>
#include <cwchar>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "rwzfs/archive/backend.h"
#include "rwzfs/fs/mount_table.h"
#include "rwzfs/fs/resolve.h"
#include "rwzfs/overlay/cow.h"

// Archive paths through Win32:
//   - Read-only opens of archive-only files return a handle from this module's
//   table. Reads and
//     seeks use the archive; the table entry is removed by close_handle.
//   - Overlay entries (and all host paths) use real Win32 handles, so reads,
//   writes and seeks are
//     native.
//   - Writes to archive paths copy the file up first (no deferral on Windows),
//   then open the
//     overlay copy.
//   - FindFirstFileW on an archive directory lists the merged view, with "."
//   and "..". Find handles
//     come from this module's table; find_next_file and find_close accept them.
// Mirrors the POSIX behaviour in src/io/overlay_posix.cpp and
// src/io/archive_io.cpp.

#include "rwzfs/trace.h"

#include <array>
#include <cstdio>
#include <type_traits>

#if defined(RWZFS_TRACE)
namespace rwz::win32::detail {

// Runs a wrapper and records it: success or failure by the API's convention (a
// BOOL is its value; a handle fails when it is INVALID_HANDLE_VALUE; a count or
// attribute fails on 0 or 0xFFFFFFFF), and GetLastError() on failure.
template <class Call, class... Args>
auto traced(const char* name, Call&& f, const char* fmt, Args... args)
{
	const auto result = f();
	using result_type = std::remove_cv_t<decltype(result)>; // const auto is
	                                                        // const bool:
	                                                        // compare
	                                                        // without it
	bool ok           = false;
	if constexpr (std::is_same_v<result_type, bool>) {
		ok = result;
	} else if constexpr (std::is_pointer_v<result_type>) {
		ok = result != INVALID_HANDLE_VALUE;
	} else {
		ok = result != 0 && result != static_cast<result_type>(-1);
	}
	const int error = ok ? 0 : static_cast<int>(GetLastError()); // read
	                                                             // before
	                                                             // anything
	                                                             // else can
	                                                             // change
	                                                             // it
	std::array<char, 256> text{};
	std::snprintf(text.data(), text.size(), fmt, args...);
	::rwz::trace::emit(name, text.data(), ok ? 1 : 0, error);
	return result;
}

} // namespace rwz::win32::detail

#define RWZ_TRACE_WIN(expr, ...) \
	::rwz::win32::detail::traced(__func__, [&] { return (expr); }, __VA_ARGS__)
#else
#define RWZ_TRACE_WIN(expr, ...) (expr)
#endif

namespace {

// Copies a wide string into a fixed buffer. Always terminated, and never
// written past the buffer.
void copy_wide(wchar_t* dst, std::size_t capacity, const wchar_t* src)
{
	const std::size_t n = (std::min)(std::wcslen(src), capacity - 1);
	std::copy_n(src, n, dst);
	dst[n] = L'\0';
}

} // namespace

namespace rwz::win32 {

namespace fs  = rwz::fs;
namespace cow = rwz::overlay::cow;

namespace {

struct archive_handle {
	std::shared_ptr<const rwz::archive::backend> backend;
	std::uint64_t inode{0};
	std::uint64_t size{0};
	std::uint64_t offset{0};
	std::int64_t mtime{0}; // the entry's modification time, seconds since
	                       // the Unix epoch
	bool directory{false}; // a directory handle: reads and seeks fail, as
	                       // on Windows
};

std::mutex& table_mutex()
{
	static std::mutex m;
	return m;
}

std::map<std::uintptr_t, archive_handle>& table()
{
	static auto* const t = new std::map<std::uintptr_t, archive_handle>();
	return *t;
}

// Handle values for archive entries: not real handles, but never 0 or
// INVALID_HANDLE_VALUE.
std::uintptr_t allocate_id()
{
	static std::uintptr_t next = 0x70000000;
	next += 4;
	return next;
}

void* to_handle(std::uintptr_t id)
{
	return reinterpret_cast<void*>(id);
}
std::uintptr_t from_handle(void* h)
{
	return reinterpret_cast<std::uintptr_t>(h);
}

DWORD win_error_of(const std::error_code& ec)
{
	switch (ec.value()) {
	case ENOENT: return ERROR_FILE_NOT_FOUND;
	case EEXIST: return ERROR_FILE_EXISTS;
	case ENOTDIR: return ERROR_PATH_NOT_FOUND;
	case ENOTEMPTY: return ERROR_DIR_NOT_EMPTY;
	case EROFS: return ERROR_WRITE_PROTECT;
	case EINVAL: return ERROR_INVALID_PARAMETER;
	default: return ERROR_ACCESS_DENIED;
	}
}

enum class route_kind { host, archive, invalid };

// Classifies a caller path. For archive paths, `out` receives the route.
route_kind classify(const wchar_t* name, std::optional<rwz::fs::mounts::route>& out)
{
	std::error_code ec;
	const auto p = rwz::fs::resolve(std::filesystem::path(name), ec);
	if (ec) {
		return route_kind::invalid;
	}
	auto r = rwz::fs::mounts::find(p);
	if (!r) {
		return route_kind::host;
	}
	out = std::move(r);
	return route_kind::archive;
}

bool is_write_access(std::uint32_t access)
{
	return (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
}

} // namespace

static void* create_file_untraced(const wchar_t* name, std::uint32_t access,
                                  std::uint32_t share, void* security,
                                  std::uint32_t disposition,
                                  std::uint32_t flags, void* template_file)
{
	std::optional<rwz::fs::mounts::route> r;
	switch (classify(name, r)) {
	case route_kind::invalid:
		SetLastError(ERROR_INVALID_NAME);
		return INVALID_HANDLE_VALUE;
	case route_kind::host:
		return CreateFileW(name,
		                   access,
		                   share,
		                   static_cast<LPSECURITY_ATTRIBUTES>(security),
		                   disposition,
		                   flags,
		                   static_cast<HANDLE>(template_file));
	case route_kind::archive: break;
	}
	if (!r->backend) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return INVALID_HANDLE_VALUE;
	}
	const auto l = cow::layer_of(*r);

	// Directories: opened with FILE_FLAG_BACKUP_SEMANTICS (as Windows
	// requires), read-only.
	const auto existing = cow::lookup(l);
	if (existing && existing->info.type == rwz::archive::kind::directory) {
		if ((flags & FILE_FLAG_BACKUP_SEMANTICS) == 0 ||
		    is_write_access(access)) {
			SetLastError(ERROR_ACCESS_DENIED);
			return INVALID_HANDLE_VALUE;
		}
		if (existing->where == cow::origin::overlay) {
			return CreateFileW(existing->host.wstring().c_str(),
			                   access,
			                   share,
			                   static_cast<LPSECURITY_ATTRIBUTES>(security),
			                   OPEN_EXISTING,
			                   flags,
			                   static_cast<HANDLE>(template_file));
		}
		archive_handle h;
		h.directory   = true;
		h.mtime       = existing->info.mtime;
		const auto id = allocate_id();
		std::lock_guard<std::mutex> lock(table_mutex());
		table().emplace(id, std::move(h));
		return to_handle(id);
	}

	if (is_write_access(access)) {
		if (r->overlay.empty()) {
			SetLastError(ERROR_WRITE_PROTECT);
			return INVALID_HANDLE_VALUE;
		}
		const bool create    = disposition == CREATE_NEW ||
		                       disposition == CREATE_ALWAYS ||
		                       disposition == OPEN_ALWAYS;
		const bool exclusive = disposition == CREATE_NEW;
		const bool truncate  = disposition == CREATE_ALWAYS ||
		                       disposition == TRUNCATE_EXISTING;
		const auto host = cow::prepare_write(l, create, exclusive, truncate);
		if (!host) {
			SetLastError(win_error_of(host.error()));
			return INVALID_HANDLE_VALUE;
		}
		return CreateFileW(host->wstring().c_str(),
		                   access,
		                   share,
		                   static_cast<LPSECURITY_ATTRIBUTES>(security),
		                   OPEN_EXISTING,
		                   flags,
		                   static_cast<HANDLE>(template_file));
	}

	const auto n = existing;
	if (!n) {
		SetLastError(ERROR_FILE_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}
	if (n->where == cow::origin::overlay) {
		return CreateFileW(n->host.wstring().c_str(),
		                   access,
		                   share,
		                   static_cast<LPSECURITY_ATTRIBUTES>(security),
		                   OPEN_EXISTING,
		                   flags,
		                   static_cast<HANDLE>(template_file));
	}
	// Archive-only file, opened read-only: a table handle.
	archive_handle h;
	h.backend     = r->backend;
	h.inode       = n->info.inode;
	h.mtime       = n->info.mtime;
	h.size        = n->info.size;
	const auto id = allocate_id();
	std::lock_guard<std::mutex> lock(table_mutex());
	table().emplace(id, std::move(h));
	return to_handle(id);
}

void* create_file(const wchar_t* name, std::uint32_t access,
                  std::uint32_t share, void* security, std::uint32_t disposition,
                  std::uint32_t flags, void* template_file)
{
	return RWZ_TRACE_WIN(create_file_untraced(name,
	                                          access,
	                                          share,
	                                          security,
	                                          disposition,
	                                          flags,
	                                          template_file),
	                     "%ls access=0x%x disposition=%u",
	                     name ? name : L"(null)",
	                     access,
	                     disposition);
}

static bool read_file_untraced(void* handle, void* buf, std::uint32_t count,
                               unsigned long* bytes_read, void* overlapped)
{
	const auto id = from_handle(handle);
	std::unique_lock<std::mutex> lock(table_mutex());
	auto it = table().find(id);
	if (it == table().end()) {
		lock.unlock();
		return ReadFile(static_cast<HANDLE>(handle),
		                buf,
		                count,
		                reinterpret_cast<LPDWORD>(bytes_read),
		                static_cast<LPOVERLAPPED>(overlapped)) != 0;
	}
	if (overlapped != nullptr) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return false;
	}
	auto& h = it->second;
	if (h.directory) {
		SetLastError(ERROR_ACCESS_DENIED); // reading a directory handle
		                                   // fails, as on Windows
		return false;
	}
	std::uint64_t got = 0;
	if (h.offset < h.size) {
		const auto want = std::min<std::uint64_t>(count, h.size - h.offset);
		std::error_code ec;
		got = h.backend->read(h.inode,
		                      static_cast<char*>(buf),
		                      static_cast<std::size_t>(want),
		                      h.offset,
		                      ec);
		if (ec) {
			SetLastError(win_error_of(ec));
			return false;
		}
		h.offset += got;
	}
	if (bytes_read != nullptr) {
		*bytes_read = static_cast<std::uint32_t>(got);
	}
	return true;
}

bool read_file(void* handle, void* buf, std::uint32_t count,
               unsigned long* bytes_read, void* overlapped)
{
	return RWZ_TRACE_WIN(read_file_untraced(handle, buf, count, bytes_read, overlapped),
	                     "handle=%p count=%u",
	                     static_cast<void*>(handle),
	                     count);
}

static std::uint32_t set_file_pointer_untraced(void* handle, long distance,
                                               long* distance_high,
                                               unsigned long method)
{
	const auto id = from_handle(handle);
	std::lock_guard<std::mutex> lock(table_mutex());
	auto it = table().find(id);
	if (it == table().end()) {
		return SetFilePointer(static_cast<HANDLE>(handle),
		                      distance,
		                      reinterpret_cast<PLONG>(distance_high),
		                      method);
	}
	auto& h = it->second;
	if (h.directory) {
		SetLastError(ERROR_INVALID_FUNCTION);
		return INVALID_SET_FILE_POINTER;
	}
	std::int64_t offset = distance;
	if (distance_high != nullptr) {
		offset = (static_cast<std::int64_t>(*distance_high) << 32) |
		         static_cast<std::uint32_t>(distance);
	}
	std::int64_t base = 0;
	switch (method) {
	case FILE_BEGIN: base = 0; break;
	case FILE_CURRENT: base = static_cast<std::int64_t>(h.offset); break;
	case FILE_END: base = static_cast<std::int64_t>(h.size); break;
	default:
		SetLastError(ERROR_INVALID_PARAMETER);
		return INVALID_SET_FILE_POINTER;
	}
	const auto target = base + offset;
	if (target < 0) {
		SetLastError(ERROR_NEGATIVE_SEEK);
		return INVALID_SET_FILE_POINTER;
	}
	h.offset = static_cast<std::uint64_t>(target);
	if (distance_high != nullptr) {
		*distance_high = static_cast<std::int32_t>(target >> 32);
	}
	return static_cast<std::uint32_t>(target & 0xffffffffu);
}

unsigned long set_file_pointer(void* handle, long distance, long* distance_high,
                               unsigned long method)
{
	return RWZ_TRACE_WIN(
	        set_file_pointer_untraced(handle, distance, distance_high, method),
	        "handle=%p distance=%d method=%u",
	        static_cast<void*>(handle),
	        distance,
	        method);
}

// ---- directory enumeration on archive paths -------------------------------

namespace {

struct find_state {
	std::vector<WIN32_FIND_DATAW> items;
	std::size_t next{0};
};

std::mutex& find_mutex()
{
	static std::mutex m;
	return m;
}

std::map<std::uintptr_t, find_state>& find_table()
{
	static auto* const t = new std::map<std::uintptr_t, find_state>();
	return *t;
}

// Windows matches names case-insensitively, with '*' (any run) and '?' (one
// character).
bool wildcard_match(const std::wstring& pat, const std::wstring& name)
{
	auto lower = [](wchar_t c) {
		return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
	};
	std::size_t p = 0, n = 0, star = std::wstring::npos, mark = 0;
	while (n < name.size()) {
		if (p < pat.size() &&
		    (pat[p] == L'?' || lower(pat[p]) == lower(name[n]))) {
			++p;
			++n;
		} else if (p < pat.size() && pat[p] == L'*') {
			star = p++;
			mark = n;
		} else if (star != std::wstring::npos) {
			p = star + 1;
			n = ++mark;
		} else {
			return false;
		}
	}
	while (p < pat.size() && pat[p] == L'*') {
		++p;
	}
	return p == pat.size();
}

std::wstring to_wide(const std::string& utf8)
{
	if (utf8.empty()) {
		return {};
	}
	const int len = MultiByteToWideChar(
	        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	std::wstring out(static_cast<std::size_t>(len), L'\0');
	MultiByteToWideChar(CP_UTF8,
	                    0,
	                    utf8.data(),
	                    static_cast<int>(utf8.size()),
	                    out.data(),
	                    len);
	return out;
}

// Unix seconds to Windows FILETIME (100 ns ticks since 1601-01-01).
FILETIME filetime_of(std::int64_t unix_seconds)
{
	constexpr std::int64_t kEpochDiff = 11644473600LL;
	const auto ticks                  = static_cast<std::uint64_t>(
	        (unix_seconds + kEpochDiff) * 10000000LL);
	FILETIME ft{};
	ft.dwLowDateTime  = static_cast<DWORD>(ticks & 0xffffffffu);
	ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
	return ft;
}

WIN32_FIND_DATAW item_of(const std::string& name, const rwz::archive::entry& info)
{
	WIN32_FIND_DATAW d{};
	const auto w = to_wide(name);
	copy_wide(d.cFileName, std::size(d.cFileName), w.c_str());
	const bool is_dir  = info.type == rwz::archive::kind::directory;
	d.dwFileAttributes = is_dir ? FILE_ATTRIBUTE_DIRECTORY
	                            : FILE_ATTRIBUTE_NORMAL;
	if ((info.mode & 0200) == 0) {
		d.dwFileAttributes |= FILE_ATTRIBUTE_READONLY;
	}
	const auto size    = is_dir ? 0ull : info.size;
	d.nFileSizeHigh    = static_cast<DWORD>(size >> 32);
	d.nFileSizeLow     = static_cast<DWORD>(size & 0xffffffffu);
	const auto ft      = filetime_of(info.mtime);
	d.ftCreationTime   = ft;
	d.ftLastAccessTime = ft;
	d.ftLastWriteTime  = ft;
	return d;
}

WIN32_FIND_DATAW dot_item(const wchar_t* name)
{
	WIN32_FIND_DATAW d{};
	copy_wide(d.cFileName, std::size(d.cFileName), name);
	d.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
	return d;
}

} // namespace

static void* find_first_file_untraced(const wchar_t* pattern, void* find_data)
{
	std::optional<rwz::fs::mounts::route> r;
	switch (classify(pattern, r)) {
	case route_kind::invalid:
		SetLastError(ERROR_INVALID_NAME);
		return INVALID_HANDLE_VALUE;
	case route_kind::host:
		return FindFirstFileW(pattern,
		                      static_cast<LPWIN32_FIND_DATAW>(find_data));
	case route_kind::archive: break;
	}
	const std::filesystem::path full(pattern);
	const auto name_pattern = full.filename().wstring();
	const auto dir          = full.parent_path();
	std::error_code ec;
	const auto dir_abs = rwz::fs::resolve(dir, ec);
	const auto dir_route = ec ? std::nullopt : rwz::fs::mounts::find(dir_abs);
	if (!dir_route || !dir_route->backend) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return INVALID_HANDLE_VALUE;
	}
	const auto l  = cow::layer_of(*dir_route);
	const auto dn = cow::lookup(l);
	if (!dn) {
		SetLastError(ERROR_PATH_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}
	if (dn->info.type != rwz::archive::kind::directory) {
		SetLastError(ERROR_PATH_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}
	const auto kids = cow::list(l);
	if (!kids) {
		SetLastError(ERROR_PATH_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}

	find_state st;
	for (const auto* dot : {L".", L".."}) {
		if (wildcard_match(name_pattern, dot)) {
			st.items.push_back(dot_item(dot));
		}
	}
	for (const auto& c : *kids) {
		const auto w = to_wide(c.name);
		if (wildcard_match(name_pattern, w)) {
			st.items.push_back(item_of(c.name, c.info));
		}
	}
	if (st.items.empty()) {
		SetLastError(ERROR_FILE_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}
	*static_cast<WIN32_FIND_DATAW*>(find_data) = st.items[0];
	st.next                                    = 1;
	const auto id                              = allocate_id();
	std::lock_guard<std::mutex> lock(find_mutex());
	find_table().emplace(id, std::move(st));
	return to_handle(id);
}

void* find_first_file(const wchar_t* pattern, void* find_data)
{
	return RWZ_TRACE_WIN(find_first_file_untraced(pattern, find_data),
	                     "%ls",
	                     pattern ? pattern : L"(null)");
}

static bool find_next_file_untraced(void* find, void* find_data)
{
	const auto id = from_handle(find);
	std::lock_guard<std::mutex> lock(find_mutex());
	auto it = find_table().find(id);
	if (it == find_table().end()) {
		return FindNextFileW(static_cast<HANDLE>(find),
		                     static_cast<LPWIN32_FIND_DATAW>(find_data)) != 0;
	}
	auto& st = it->second;
	if (st.next >= st.items.size()) {
		SetLastError(ERROR_NO_MORE_FILES);
		return false;
	}
	*static_cast<WIN32_FIND_DATAW*>(find_data) = st.items[st.next++];
	return true;
}

bool find_next_file(void* find, void* find_data)
{
	return RWZ_TRACE_WIN(find_next_file_untraced(find, find_data),
	                     "find=%p",
	                     static_cast<void*>(find));
}

static bool find_close_untraced(void* find)
{
	const auto id = from_handle(find);
	{
		std::lock_guard<std::mutex> lock(find_mutex());
		if (find_table().erase(id) == 1) {
			return true;
		}
	}
	return FindClose(static_cast<HANDLE>(find)) != 0;
}

bool find_close(void* find)
{
	return RWZ_TRACE_WIN(find_close_untraced(find),
	                     "find=%p",
	                     static_cast<void*>(find));
}

static bool create_directory_untraced(const wchar_t* path, void* security)
{
	std::optional<rwz::fs::mounts::route> r;
	switch (classify(path, r)) {
	case route_kind::invalid:
		SetLastError(ERROR_INVALID_NAME);
		return false;
	case route_kind::host:
		return CreateDirectoryW(path,
		                        static_cast<LPSECURITY_ATTRIBUTES>(
		                                security)) != 0;
	case route_kind::archive: break;
	}
	(void)security;
	if (!r->backend) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return false;
	}
	if (r->overlay.empty()) {
		SetLastError(ERROR_WRITE_PROTECT);
		return false;
	}
	if (const auto err = cow::create_dir(cow::layer_of(*r))) {
		SetLastError(win_error_of(err));
		return false;
	}
	return true;
}

bool create_directory(const wchar_t* path, void* security)
{
	return RWZ_TRACE_WIN(create_directory_untraced(path, security),
	                     "%ls",
	                     path ? path : L"(null)");
}

static bool delete_file_untraced(const wchar_t* path)
{
	std::optional<rwz::fs::mounts::route> r;
	switch (classify(path, r)) {
	case route_kind::invalid:
		SetLastError(ERROR_INVALID_NAME);
		return false;
	case route_kind::host: return DeleteFileW(path) != 0;
	case route_kind::archive: break;
	}
	if (!r->backend) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return false;
	}
	if (r->overlay.empty()) {
		SetLastError(ERROR_WRITE_PROTECT);
		return false;
	}
	if (const auto err = cow::remove_file(cow::layer_of(*r))) {
		SetLastError(win_error_of(err));
		return false;
	}
	return true;
}

bool delete_file(const wchar_t* path)
{
	return RWZ_TRACE_WIN(delete_file_untraced(path), "%ls", path ? path : L"(null)");
}

static bool remove_directory_untraced(const wchar_t* path)
{
	std::optional<rwz::fs::mounts::route> r;
	switch (classify(path, r)) {
	case route_kind::invalid:
		SetLastError(ERROR_INVALID_NAME);
		return false;
	case route_kind::host: return RemoveDirectoryW(path) != 0;
	case route_kind::archive: break;
	}
	if (!r->backend) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return false;
	}
	if (r->overlay.empty()) {
		SetLastError(ERROR_WRITE_PROTECT);
		return false;
	}
	if (const auto err = cow::remove_dir(cow::layer_of(*r))) {
		SetLastError(win_error_of(err));
		return false;
	}
	return true;
}

bool remove_directory(const wchar_t* path)
{
	return RWZ_TRACE_WIN(remove_directory_untraced(path),
	                     "%ls",
	                     path ? path : L"(null)");
}

static bool close_handle_untraced(void* handle)
{
	const auto id = from_handle(handle);
	{
		std::lock_guard<std::mutex> lock(table_mutex());
		if (table().erase(id) == 1) {
			return true;
		}
	}
	return CloseHandle(static_cast<HANDLE>(handle)) != 0;
}

bool close_handle(void* handle)
{
	return RWZ_TRACE_WIN(close_handle_untraced(handle),
	                     "handle=%p",
	                     static_cast<void*>(handle));
}

// ---- METADATA-3
// -----------------------------------------------------------------------------------------------------

namespace {

// True for a handle the archive layer issued (a table handle). Overlay and host
// handles are OS handles.
bool is_archive_handle(void* handle)
{
	std::lock_guard<std::mutex> lock(table_mutex());
	return table().contains(from_handle(handle));
}

} // namespace

static bool write_file_untraced(void* handle, const void* buf, std::uint32_t count,
                                unsigned long* written, void* overlapped)
{
	assert(buf != nullptr || count == 0); // WriteFile with no buffer is
	                                      // only valid for an empty write
	if (is_archive_handle(handle)) {
		SetLastError(ERROR_ACCESS_DENIED); // archive files are read-only
		return false;
	}
	DWORD n       = 0;
	const BOOL ok = ::WriteFile(static_cast<HANDLE>(handle),
	                            buf,
	                            count,
	                            &n,
	                            static_cast<LPOVERLAPPED>(overlapped));
	if (written != nullptr) {
		*written = static_cast<std::uint32_t>(n);
	}
	return ok != FALSE;
}

bool write_file(void* handle, const void* buf, std::uint32_t count,
                unsigned long* written, void* overlapped)
{
	return RWZ_TRACE_WIN(write_file_untraced(handle, buf, count, written, overlapped),
	                     "handle=%p count=%u",
	                     static_cast<void*>(handle),
	                     count);
}

static std::uint32_t get_file_size_untraced(void* handle, std::uint32_t* high)
{
	{
		std::lock_guard<std::mutex> lock(table_mutex());
		const auto it = table().find(from_handle(handle));
		if (it != table().end()) {
			if (high != nullptr) {
				*high = static_cast<std::uint32_t>(
				        it->second.size >> 32);
			}
			SetLastError(NO_ERROR);
			return static_cast<std::uint32_t>(it->second.size &
			                                  0xffffffffu);
		}
	}
	return ::GetFileSize(static_cast<HANDLE>(handle),
	                     reinterpret_cast<DWORD*>(high));
}

std::uint32_t get_file_size(void* handle, std::uint32_t* high)
{
	return RWZ_TRACE_WIN(get_file_size_untraced(handle, high),
	                     "handle=%p",
	                     static_cast<void*>(handle));
}

static bool set_end_of_file_untraced(void* handle)
{
	if (is_archive_handle(handle)) {
		SetLastError(ERROR_ACCESS_DENIED);
		return false;
	}
	return ::SetEndOfFile(static_cast<HANDLE>(handle)) != FALSE;
}

bool set_end_of_file(void* handle)
{
	return RWZ_TRACE_WIN(set_end_of_file_untraced(handle),
	                     "handle=%p",
	                     static_cast<void*>(handle));
}

static bool get_file_time_untraced(void* handle, void* creation, void* access,
                                   void* write)
{
	{
		std::lock_guard<std::mutex> lock(table_mutex());
		const auto it = table().find(from_handle(handle));
		if (it != table().end()) {
			// Archives keep only the modification time: creation
			// and access times are reported as zero.
			if (creation != nullptr) {
				*static_cast<FILETIME*>(creation) = {};
			}
			if (access != nullptr) {
				*static_cast<FILETIME*>(access) = {};
			}
			if (write != nullptr) {
				*static_cast<FILETIME*>(write) = filetime_of(
				        it->second.mtime);
			}
			return true;
		}
	}
	return ::GetFileTime(static_cast<HANDLE>(handle),
	                     static_cast<FILETIME*>(creation),
	                     static_cast<FILETIME*>(access),
	                     static_cast<FILETIME*>(write)) != FALSE;
}

bool get_file_time(void* handle, void* creation, void* access, void* write)
{
	return RWZ_TRACE_WIN(get_file_time_untraced(handle, creation, access, write),
	                     "handle=%p",
	                     static_cast<void*>(handle));
}

static bool set_file_time_untraced(void* handle, const void* creation,
                                   const void* access, const void* write)
{
	if (is_archive_handle(handle)) {
		SetLastError(ERROR_ACCESS_DENIED); // times are not changed
		                                   // through an archive
		return false;
	}
	return ::SetFileTime(static_cast<HANDLE>(handle),
	                     static_cast<const FILETIME*>(creation),
	                     static_cast<const FILETIME*>(access),
	                     static_cast<const FILETIME*>(write)) != FALSE;
}

bool set_file_time(void* handle, const void* creation, const void* access,
                   const void* write)
{
	return RWZ_TRACE_WIN(set_file_time_untraced(handle, creation, access, write),
	                     "handle=%p",
	                     static_cast<void*>(handle));
}

static std::uint32_t get_file_attributes_untraced(const wchar_t* path)
{
	assert(path != nullptr);
	std::optional<rwz::fs::mounts::route> r;
	switch (classify(path, r)) {
	case route_kind::invalid:
		SetLastError(ERROR_INVALID_NAME);
		return INVALID_FILE_ATTRIBUTES;
	case route_kind::host: return ::GetFileAttributesW(path);
	case route_kind::archive: break;
	}
	if (!r->backend) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return INVALID_FILE_ATTRIBUTES;
	}
	const auto n = cow::lookup(cow::layer_of(*r));
	if (!n) {
		SetLastError(ERROR_FILE_NOT_FOUND);
		return INVALID_FILE_ATTRIBUTES;
	}
	if (n->where == cow::origin::overlay) {
		return ::GetFileAttributesW(n->host.wstring().c_str());
	}
	std::uint32_t attributes = n->info.type == rwz::archive::kind::directory
	                                 ? FILE_ATTRIBUTE_DIRECTORY
	                                 : FILE_ATTRIBUTE_NORMAL;
	if ((n->info.mode & 0200u) == 0) {
		attributes |= FILE_ATTRIBUTE_READONLY;
	}
	return attributes;
}

std::uint32_t get_file_attributes(const wchar_t* path)
{
	return RWZ_TRACE_WIN(get_file_attributes_untraced(path),
	                     "%ls",
	                     path ? path : L"(null)");
}

static bool set_file_attributes_untraced(const wchar_t* path, std::uint32_t attributes)
{
	assert(path != nullptr);
	std::optional<rwz::fs::mounts::route> r;
	switch (classify(path, r)) {
	case route_kind::invalid:
		SetLastError(ERROR_INVALID_NAME);
		return false;
	case route_kind::host:
		return ::SetFileAttributesW(path, attributes) != FALSE;
	case route_kind::archive: break;
	}
	if (!r->backend) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return false;
	}
	if (r->overlay.empty()) {
		SetLastError(ERROR_WRITE_PROTECT);
		return false;
	}
	const auto l = cow::layer_of(*r);
	const auto n = cow::lookup(l);
	if (!n) {
		SetLastError(ERROR_FILE_NOT_FOUND);
		return false;
	}
	if (n->info.type == rwz::archive::kind::directory) {
		SetLastError(ERROR_ACCESS_DENIED); // as the POSIX side:
		                                   // directories refuse
		                                   // attribute changes
		return false;
	}
	// The read-only attribute is the owner-write bit: clear it, or set it
	// back.
	std::uint32_t mode = n->info.mode & 07777u;
	if ((attributes & FILE_ATTRIBUTE_READONLY) != 0) {
		mode &= ~0222u;
	} else {
		mode |= 0200u;
	}
	const auto ec = cow::set_mode(l, mode);
	if (ec) {
		SetLastError(win_error_of(ec));
		return false;
	}
	return true;
}

bool set_file_attributes(const wchar_t* path, std::uint32_t attributes)
{
	return RWZ_TRACE_WIN(set_file_attributes_untraced(path, attributes),
	                     "%ls attributes=0x%x",
	                     path ? path : L"(null)",
	                     attributes);
}

static bool path_file_exists_untraced(const wchar_t* path)
{
	assert(path != nullptr);
	return get_file_attributes(path) != INVALID_FILE_ATTRIBUTES;
}

bool path_file_exists(const wchar_t* path)
{
	return RWZ_TRACE_WIN(path_file_exists_untraced(path),
	                     "%ls",
	                     path ? path : L"(null)");
}

static bool move_file_ex_untraced(const wchar_t* from, const wchar_t* to,
                                  std::uint32_t flags)
{
	assert(from != nullptr && to != nullptr);
	std::optional<rwz::fs::mounts::route> rf;
	std::optional<rwz::fs::mounts::route> rt;
	const auto kf = classify(from, rf);
	const auto kt = classify(to, rt);
	if (kf == route_kind::invalid || kt == route_kind::invalid) {
		SetLastError(ERROR_INVALID_NAME);
		return false;
	}
	if (kf == route_kind::host && kt == route_kind::host) {
		return ::MoveFileExW(from, to, flags) != FALSE;
	}
	if (kf != route_kind::archive || kt != route_kind::archive) {
		SetLastError(ERROR_NOT_SAME_DEVICE); // an archive and the host
		                                     // are different volumes
		return false;
	}
	// Within the archive: as MoveFileEx, an existing target is replaced
	// only when asked to.
	if (cow::lookup(cow::layer_of(*rt)) &&
	    (flags & MOVEFILE_REPLACE_EXISTING) == 0) {
		SetLastError(ERROR_ALREADY_EXISTS);
		return false;
	}
	const auto ec = cow::rename_file(cow::layer_of(*rf), cow::layer_of(*rt));
	if (ec) {
		SetLastError(win_error_of(ec));
		return false;
	}
	return true;
}

bool move_file_ex(const wchar_t* from, const wchar_t* to, std::uint32_t flags)
{
	return RWZ_TRACE_WIN(move_file_ex_untraced(from, to, flags),
	                     "%ls -> %ls flags=0x%x",
	                     from ? from : L"(null)",
	                     to ? to : L"(null)",
	                     flags);
}

static bool move_file_untraced(const wchar_t* from, const wchar_t* to)
{
	return move_file_ex(from, to, 0);
}

bool move_file(const wchar_t* from, const wchar_t* to)
{
	return RWZ_TRACE_WIN(move_file_untraced(from, to),
	                     "%ls -> %ls",
	                     from ? from : L"(null)",
	                     to ? to : L"(null)");
}

static std::uint32_t get_temp_file_name_untraced(const wchar_t* dir,
                                                 const wchar_t* prefix,
                                                 std::uint32_t unique, wchar_t* out)
{
	assert(dir != nullptr && prefix != nullptr && out != nullptr); // out
	                                                               // holds
	                                                               // MAX_PATH
	                                                               // characters
	std::optional<rwz::fs::mounts::route> r;
	const auto kind = classify(dir, r);
	if (kind == route_kind::host) {
		return ::GetTempFileNameW(dir, prefix, unique, out);
	}
	if (kind == route_kind::invalid) {
		SetLastError(ERROR_INVALID_NAME);
		return 0;
	}
	// An archive folder: try names until one can be created exclusively
	// (CREATE_NEW), in the overlay.
	std::wstring folder(dir);
	if (!folder.empty() && folder.back() != L'\\' && folder.back() != L'/') {
		folder += L'\\';
	}
	std::uint32_t number = unique != 0 ? unique : (GetTickCount() & 0xffffu);
	for (int attempt = 0; attempt < 0x10000; ++attempt, ++number) {
		std::wostringstream hex;
		hex << std::hex << (number & 0xffffu);
		const std::wstring name = folder + prefix + hex.str() + L".TMP";
		void* handle            = create_file(name.c_str(),
		                                      GENERIC_WRITE,
		                                      0,
		                                      nullptr,
		                                      CREATE_NEW,
		                                      FILE_ATTRIBUTE_NORMAL,
		                                      nullptr);
		if (handle != INVALID_HANDLE_VALUE) {
			(void)close_handle(handle); // just created: a failed
			                            // close leaves nothing to
			                            // undo
			copy_wide(out, MAX_PATH, name.c_str());
			return number;
		}
		if (GetLastError() != ERROR_FILE_EXISTS) {
			return 0;
		}
	}
	SetLastError(ERROR_FILE_EXISTS);
	return 0;
}

std::uint32_t get_temp_file_name(const wchar_t* dir, const wchar_t* prefix,
                                 std::uint32_t unique, wchar_t* out)
{
	return RWZ_TRACE_WIN(get_temp_file_name_untraced(dir, prefix, unique, out),
	                     "%ls prefix=%ls unique=%u",
	                     dir ? dir : L"(null)",
	                     prefix ? prefix : L"(null)",
	                     unique);
}

// ---- CRT directory listing: _wfindfirst, _wfindnext, _findclose
// ----------------------------------------------------

namespace {

// FILETIME (100 ns ticks since 1601) as time_t (seconds since 1970).
std::int64_t time_t_of(FILETIME const& ft)
{
	const auto ticks = (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) |
	                   ft.dwLowDateTime;
	return static_cast<std::int64_t>(ticks / 10000000ULL) - 11644473600LL;
}

// The CRT's record from the Win32 one: the attributes, size, times and name the
// caller reads.
void copy_entry(WIN32_FIND_DATAW const& find, _wfinddata_t* out)
{
	out->attrib      = find.dwFileAttributes;
	out->size        = static_cast<_fsize_t>(find.nFileSizeLow);
	out->time_create = static_cast<time_t>(time_t_of(find.ftCreationTime));
	out->time_access = static_cast<time_t>(time_t_of(find.ftLastAccessTime));
	out->time_write = static_cast<time_t>(time_t_of(find.ftLastWriteTime));
	copy_wide(out->name, std::size(out->name), find.cFileName);
}

} // namespace

std::intptr_t wfindfirst(const wchar_t* pattern, void* data)
{
	WIN32_FIND_DATAW find = {};
	void* handle          = find_first_file(pattern, &find);
	if (handle == INVALID_HANDLE_VALUE) {
		errno = ENOENT;
		return -1;
	}
	copy_entry(find, static_cast<_wfinddata_t*>(data));
	return reinterpret_cast<std::intptr_t>(handle);
}

int wfindnext(std::intptr_t handle, void* data)
{
	WIN32_FIND_DATAW find = {};
	if (!find_next_file(reinterpret_cast<void*>(handle), &find)) {
		errno = ENOENT; // no more entries
		return -1;
	}
	copy_entry(find, static_cast<_wfinddata_t*>(data));
	return 0;
}

int findclose(std::intptr_t handle)
{
	return find_close(reinterpret_cast<void*>(handle)) ? 0 : -1;
}

namespace {

// The 64-bit record: the same fields, with a 64-bit size and 64-bit times.
void copy_entry64(WIN32_FIND_DATAW const& find, _wfinddatai64_t* out)
{
	out->attrib = find.dwFileAttributes;
	out->size   = (static_cast<std::int64_t>(find.nFileSizeHigh) << 32) |
	              find.nFileSizeLow;
	out->time_create = static_cast<std::int64_t>(time_t_of(find.ftCreationTime));
	out->time_access = static_cast<std::int64_t>(time_t_of(find.ftLastAccessTime));
	out->time_write = static_cast<std::int64_t>(time_t_of(find.ftLastWriteTime));
	copy_wide(out->name, std::size(out->name), find.cFileName);
}

} // namespace

std::intptr_t wfindfirsti64(const wchar_t* pattern, void* data)
{
	WIN32_FIND_DATAW find = {};
	void* handle          = find_first_file(pattern, &find);
	if (handle == INVALID_HANDLE_VALUE) {
		errno = ENOENT;
		return -1;
	}
	copy_entry64(find, static_cast<_wfinddatai64_t*>(data));
	return reinterpret_cast<std::intptr_t>(handle);
}

int wfindnexti64(std::intptr_t handle, void* data)
{
	WIN32_FIND_DATAW find = {};
	if (!find_next_file(reinterpret_cast<void*>(handle), &find)) {
		errno = ENOENT; // no more entries
		return -1;
	}
	copy_entry64(find, static_cast<_wfinddatai64_t*>(data));
	return 0;
}

} // namespace rwz::win32

#endif // defined(_WIN32)
