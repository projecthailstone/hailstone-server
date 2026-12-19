#pragma once
// Reentrant libc helpers (zone-hosts.md 3.8, slice H5-2). localtime() and gmtime() return a pointer to one static
// struct per process, and strtok() keeps its position in one static pointer, which another zone thread of a host can
// overwrite while it is used; these keep the state in the caller's variables instead. Use them, not localtime(),
// gmtime() or strtok(), anywhere in common and zone.
#include <cstring>
#include <ctime>

namespace hs {

inline std::tm LocalTime(std::time_t t)
{
	std::tm out{};
#ifdef _WIN32
	localtime_s(&out, &t);
#else
	localtime_r(&t, &out);
#endif
	return out;
}

inline std::tm UtcTime(std::time_t t)
{
	std::tm out{};
#ifdef _WIN32
	gmtime_s(&out, &t);
#else
	gmtime_r(&t, &out);
#endif
	return out;
}

// strtok_r: pass the same `save` to every call of one scan.
inline char* StrTok(char* str, const char* delim, char** save)
{
#ifdef _WIN32
	return strtok_s(str, delim, save);
#else
	return strtok_r(str, delim, save);
#endif
}

} // namespace hs
