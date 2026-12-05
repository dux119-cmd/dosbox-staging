#pragma once

// Call tracing for the rwz wrappers. One line per traced call: the call, its
// arguments, the result, and errno when the call failed. Enabled by cmake
// -DRWZFS_TRACE=ON; when it is off, RWZ_TRACE_CALL is the bare expression, so
// the trace arguments are never evaluated and the cost is zero. Output goes to
// the file named by RWZFS_TRACE_FILE (environment variable), or to stderr when
// that is unset.
//
// Usage, at the return of a wrapper (the call name is the enclosing function,
// from __func__):
//   return RWZ_TRACE_CALL(open_untraced(path, flags), "%s flags=0x%x", path,
//   flags);

#if defined(RWZFS_TRACE)

#include <array>
#include <cerrno>
#include <cstdio>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>

namespace rwz::trace {

// Writes one trace line. Defined in trace.cpp.
void emit(const char* call, const char* args, long long result, int error);

// Runs the call, records it with its arguments (formatted with the printf-style
// fmt), and returns the result unchanged. An integer result is recorded as its
// value, and fails when negative. A pointer result is recorded as 1 (it exists)
// or 0 (null), and fails when null.
template <class Call, class... Args>
auto call(const char* name, Call&& f, const char* fmt, Args... args)
{
	const auto result = f();
	// if constexpr: only the branch for the result's own type is compiled
	// (a pointer is not compared with 0).
	bool failed        = false;
	long long recorded = 0;
	if constexpr (std::is_pointer_v<decltype(result)>) {
		failed   = result == nullptr;
		recorded = failed ? 0 : 1;
	} else {
		failed   = result < 0;
		recorded = static_cast<long long>(result);
	}
	const int error = failed ? errno : 0; // read before anything else can
	                                      // change errno
	std::array<char, 256> text{};
	std::snprintf(text.data(), text.size(), fmt, args...);
	emit(name, text.data(), recorded, error);
	return result;
}

// The same for a call that reports failure through an error_code
// (std::filesystem style). The recorded error is the error_code's value. A void
// result is recorded as 0.
template <class Call, class... Args>
auto call_ec(const char* name, const std::error_code& ec, Call&& f,
             const char* fmt, Args... args)
{
	using result_type = std::invoke_result_t<Call>;
	std::array<char, 256> text{};
	if constexpr (std::is_void_v<result_type>) {
		f();
		std::snprintf(text.data(), text.size(), fmt, args...);
		emit(name, text.data(), 0, ec.value());
	} else {
		const auto result        = f();
		const long long recorded = static_cast<long long>(result);
		std::snprintf(text.data(), text.size(), fmt, args...);
		emit(name, text.data(), recorded, ec.value());
		return result;
	}
}

// Records an event that has no result (a mount, an unmount). Written as: event
// <name> <args>.
void emit_event(const char* name, const char* args);

// Human labels for descriptors and directories: a descriptor opened at a path
// is shown as 40:"data/my.file", and a directory as its pointer followed by its
// path. Unbound numbers are shown as they are.
void bind_fd(int fd, const char* path);
void forget_fd(int fd);
std::string fd_label(int fd);
void bind_dir(const void* dir, const char* path);
void forget_dir(const void* dir);
std::string dir_label(const void* dir);

template <class... Args>
void event(const char* name, const char* fmt, Args... args)
{
	std::array<char, 256> text{};
	std::snprintf(text.data(), text.size(), fmt, args...);
	emit_event(name, text.data());
}

} // namespace rwz::trace

#define RWZ_TRACE_EVENT(name, fmt, ...) \
	::rwz::trace::event(name, fmt, __VA_ARGS__)
#define RWZ_TRACE_FD(fd)              ::rwz::trace::fd_label(fd).c_str()
#define RWZ_TRACE_BIND_FD(fd, path)   ::rwz::trace::bind_fd(fd, path)
#define RWZ_TRACE_FORGET_FD(fd)       ::rwz::trace::forget_fd(fd)
#define RWZ_TRACE_DIR(dir)            ::rwz::trace::dir_label(dir).c_str()
#define RWZ_TRACE_BIND_DIR(dir, path) ::rwz::trace::bind_dir(dir, path)
#define RWZ_TRACE_FORGET_DIR(dir)     ::rwz::trace::forget_dir(dir)
#define RWZ_TRACE_CALL(expr, ...) \
	::rwz::trace::call(__func__, [&] { return (expr); }, __VA_ARGS__)
#define RWZ_TRACE_CALL_EC(ec, expr, ...) \
	::rwz::trace::call_ec(__func__, ec, [&] { return (expr); }, __VA_ARGS__)

#else

#define RWZ_TRACE_EVENT(name, fmt, ...)  ((void)0)
#define RWZ_TRACE_FD(fd)                 ""
#define RWZ_TRACE_BIND_FD(fd, path)      ((void)0)
#define RWZ_TRACE_FORGET_FD(fd)          ((void)0)
#define RWZ_TRACE_DIR(dir)               ""
#define RWZ_TRACE_BIND_DIR(dir, path)    ((void)0)
#define RWZ_TRACE_FORGET_DIR(dir)        ((void)0)
#define RWZ_TRACE_CALL(expr, ...)        (expr)
#define RWZ_TRACE_CALL_EC(ec, expr, ...) (expr)

#endif
