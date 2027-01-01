#include "file.hpp"

#include "log.hpp"
#include "utf8.hpp"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <system_error>

constexpr const wchar_t* TEMPORARY_SUFFIX = L".tmp";
constexpr DWORD FIRST_PATH_BUFFER = 260;
constexpr DWORD LONGEST_PATH = 32768; // the Windows limit for long paths, in UTF-16 units
#define APP_FOLDER_NAME "enip-scan"

FILE* file_open(const std::string& path, const wchar_t* mode)
{
    std::vector<wchar_t> wide_path;
    if (!utf8_to_wide(path, wide_path))
    {
        return nullptr;
    }
    return _wfopen(wide_path.data(), mode);
}

bool file_read_all(const std::string& path, std::string& out)
{
    out.clear();
    FILE* file = file_open(path, L"rb");
    if (file == nullptr)
    {
        return false;
    }

    if (_fseeki64(file, 0, SEEK_END) != 0)
    {
        fclose(file);
        return false;
    }
    long long size = _ftelli64(file);
    if (size < 0 || _fseeki64(file, 0, SEEK_SET) != 0)
    {
        fclose(file);
        return false;
    }

    out.resize((size_t)size);
    size_t read = fread(out.data(), 1, out.size(), file);
    fclose(file);
    if (read != out.size())
    {
        out.clear();
        return false;
    }
    return true;
}

bool file_write_all(const std::string& path, const std::string& text)
{
    std::vector<wchar_t> wide_path;
    if (!utf8_to_wide(path, wide_path))
    {
        log_error("not a valid path: %s", path.c_str());
        return false;
    }
    std::wstring temporary = std::wstring(wide_path.data()) + TEMPORARY_SUFFIX;

    FILE* file = _wfopen(temporary.c_str(), L"wb");
    if (file == nullptr)
    {
        log_error("can't create a temporary file next to %s", path.c_str());
        return false;
    }
    size_t written = fwrite(text.data(), 1, text.size(), file);
    bool flushed = fflush(file) == 0;
    bool closed = fclose(file) == 0;
    if (written != text.size() || !flushed || !closed)
    {
        DeleteFileW(temporary.c_str());
        log_error("can't write %s", path.c_str());
        return false;
    }

    // Replacing an existing file in one step needs the platform API (stdio can't).
    if (!MoveFileExW(temporary.c_str(), wide_path.data(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        DeleteFileW(temporary.c_str());
        log_error("can't replace %s", path.c_str());
        return false;
    }
    return true;
}

bool file_exists(const std::string& path)
{
    std::vector<wchar_t> wide_path;
    if (!utf8_to_wide(path, wide_path))
    {
        return false;
    }
    DWORD attributes = GetFileAttributesW(wide_path.data());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool file_stamp(const std::string& path, uint64_t& write_time, uint64_t& size)
{
    std::vector<wchar_t> wide_path;
    WIN32_FILE_ATTRIBUTE_DATA attributes;
    if (!utf8_to_wide(path, wide_path) ||
        !GetFileAttributesExW(wide_path.data(), GetFileExInfoStandard, &attributes))
    {
        return false;
    }
    write_time = ((uint64_t)attributes.ftLastWriteTime.dwHighDateTime << 32) |
                 attributes.ftLastWriteTime.dwLowDateTime;
    size = ((uint64_t)attributes.nFileSizeHigh << 32) | attributes.nFileSizeLow;
    return true;
}

bool file_make_folder(const std::string& path)
{
    std::vector<wchar_t> wide;
    if (!utf8_to_wide(path, wide))
    {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(wide.data()), error);
    return !error;
}

std::string file_executable_path()
{
    // GetModuleFileNameW truncates silently (returns the buffer size): grow until it fits.
    std::vector<wchar_t> path(FIRST_PATH_BUFFER);
    DWORD len = 0;
    while (true)
    {
        len = GetModuleFileNameW(nullptr, path.data(), (DWORD)path.size());
        if (len == 0 || len < path.size() || path.size() >= LONGEST_PATH)
        {
            break;
        }
        path.resize(path.size() * 2);
    }
    std::string result;
    if (len == 0 || len >= path.size() || !utf8_from_wide(path.data(), result))
    {
        return "";
    }
    return result;
}

std::string file_executable_folder()
{
    return file_folder_of(file_executable_path());
}

std::string file_windows_folder()
{
    // Called with no buffer, GetWindowsDirectoryW returns the size needed (with the NUL).
    UINT needed = GetWindowsDirectoryW(nullptr, 0);
    if (needed == 0)
    {
        return "";
    }
    std::vector<wchar_t> path(needed);
    UINT len = GetWindowsDirectoryW(path.data(), needed);
    std::string folder;
    if (len == 0 || len >= needed || !utf8_from_wide(path.data(), folder))
    {
        return "";
    }
    if (folder.back() != '\\')
    {
        folder += '\\';
    }
    return folder;
}

std::string file_app_data_folder()
{
    const wchar_t* app_data = _wgetenv(L"LOCALAPPDATA");
    std::string folder;
    if (app_data == nullptr || !utf8_from_wide(app_data, folder) || folder.empty())
    {
        return file_executable_folder();
    }
    folder += "\\" APP_FOLDER_NAME "\\";
    if (!file_make_folder(folder))
    {
        return file_executable_folder();
    }
    return folder;
}

std::string file_folder_of(const std::string& path)
{
    size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? "" : path.substr(0, slash + 1);
}

bool file_is_absolute(const std::string& path)
{
    if (path.size() >= 2 && path[1] == ':')
    {
        return true;
    }
    return !path.empty() && (path[0] == '\\' || path[0] == '/');
}
