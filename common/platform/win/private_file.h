#pragma once

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#include <filesystem>
#include <string>

namespace hs::win {

// Do not let a secret or an unpublished script inherit the parent directory's permissions.
// File systems without persistent ACLs cannot enforce the owner-only contract.
inline HANDLE CreatePrivateFile(const std::filesystem::path& path)
{
	wchar_t root[MAX_PATH]{};
	DWORD flags = 0;
	if (!GetVolumePathNameW(std::filesystem::absolute(path).c_str(), root, MAX_PATH) ||
	    !GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) || !(flags & FILE_PERSISTENT_ACLS)) {
		return INVALID_HANDLE_VALUE;
	}
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
		L"D:P(A;;FA;;;OW)", SDDL_REVISION_1, &descriptor, nullptr)) {
		return INVALID_HANDLE_VALUE;
	}
	SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
	const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, &attributes, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	LocalFree(descriptor);
	return file;
}

inline bool WriteAndFlush(HANDLE file, const std::string& text)
{
	DWORD count = 0;
	const bool ok = text.size() <= MAXDWORD &&
		::WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &count, nullptr) &&
		count == text.size() && FlushFileBuffers(file);
	return CloseHandle(file) && ok;
}

} // namespace hs::win
#endif
