#include "rwzfs/trace.h"

#if defined(RWZFS_TRACE)

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

namespace rwz::trace {

namespace {

// The line being written. An identical line that follows is not printed again:
// a dot is added to the end of this one.
struct pending_line {
	pending_line()
	        : text(),
	          open(false) {} // every member in the list: -Weffc++
	std::string text;
	bool open;
};

pending_line& pending()
{
	static pending_line line;
	return line;
}

std::FILE* sink()
{
	// Opened once. The file is the host's, not the archive's: this is
	// written with the C runtime directly.
	static std::FILE* out = [] {
		const char* path = std::getenv("RWZFS_TRACE_FILE");
		std::FILE* file = path != nullptr ? std::fopen(path, "w") : nullptr;
		std::FILE* result = file != nullptr ? file : stderr;
		std::atexit([] { // the last line may still be open (repeats):
		                 // end it
			if (pending().open) {
				std::fputc('\n', sink());
			}
		});
		return result;
	}();
	return out;
}

std::mutex& sink_mutex()
{
	static std::mutex mutex;
	return mutex;
}

std::unordered_map<int, std::string>& fd_names()
{
	static auto* const names = new std::unordered_map<int, std::string>();
	return *names;
}

std::unordered_map<std::uintptr_t, std::string>& dir_names()
{
	static auto* const names = new std::unordered_map<std::uintptr_t, std::string>();
	return *names;
}

// Writes one line (the caller holds sink_mutex()). Consecutive identical lines
// become one line with a dot per repeat.
void write_line(const std::string& text)
{
	std::FILE* out     = sink();
	pending_line& line = pending();
	if (line.open && line.text == text) {
		std::fputc('.', out);
		return;
	}
	if (line.open) {
		std::fputc('\n', out);
	}
	std::fprintf(out, "TRACE: %s", text.c_str());
	line.text = text;
	line.open = true;
}

} // namespace

void emit(const char* call, const char* args, long long result, int error)
{
	std::string text = std::string(call) + " " + args + " -> " +
	                   std::to_string(result);
	if (error != 0) {
		text += " errno=" + std::to_string(error);
	}
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	write_line(text);
}

void emit_event(const char* name, const char* args)
{
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	write_line(std::string("event ") + name + " " + args);
}

void bind_fd(int fd, const char* path)
{
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	fd_names()[fd] = std::to_string(fd) + ":\"" +
	                 (path != nullptr ? path : "(null)") + "\"";
}

void forget_fd(int fd)
{
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	fd_names().erase(fd);
}

std::string fd_label(int fd)
{
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	const auto it = fd_names().find(fd);
	return it != fd_names().end() ? it->second : std::to_string(fd);
}

void bind_dir(const void* dir, const char* path)
{
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	const auto key   = reinterpret_cast<std::uintptr_t>(dir);
	dir_names()[key] = std::to_string(key) + ":\"" +
	                   (path != nullptr ? path : "(null)") + "\"";
}

void forget_dir(const void* dir)
{
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	dir_names().erase(reinterpret_cast<std::uintptr_t>(dir));
}

std::string dir_label(const void* dir)
{
	const std::scoped_lock<std::mutex> lock(sink_mutex());
	const auto key = reinterpret_cast<std::uintptr_t>(dir);
	const auto it  = dir_names().find(key);
	return it != dir_names().end() ? it->second : std::to_string(key);
}

} // namespace rwz::trace

#endif // defined(RWZFS_TRACE)
