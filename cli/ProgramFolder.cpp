#include "ProgramFolder.h"

// Apart from the rest of the program: windows.h turns words such as small and near into something else.
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <cstdint>
#include <string>
#include <system_error>

std::filesystem::path programFolder(const char* calledAs) {
    std::error_code error;
#ifdef _WIN32
    std::wstring name(32768, L'\0');
    name.resize(GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size())));
    if (!name.empty()) return std::filesystem::path(name).parent_path();
#elif defined(__APPLE__)
    std::string name(4096, '\0');
    uint32_t size = static_cast<uint32_t>(name.size());
    if (_NSGetExecutablePath(name.data(), &size) == 0) return std::filesystem::weakly_canonical(std::filesystem::path(name.c_str()), error).parent_path();
#else
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", error);
    if (!error) return self.parent_path();
#endif
    return std::filesystem::weakly_canonical(std::filesystem::path(calledAs), error).parent_path();
}
