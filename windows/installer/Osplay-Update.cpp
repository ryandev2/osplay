#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstring>
#include <iterator>
#include <string>

namespace {

constexpr int kSetupResource = 101;
constexpr DWORD kRestartRequired = 3010;
constexpr wchar_t kTitle[] = L"Osplay Ryan Fork Update";

int alert(const std::wstring& message, DWORD code, UINT icon = MB_ICONERROR) {
    MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | icon);
    return static_cast<int>(code);
}

int run_setup(const std::wstring& path, const std::wstring& directory) {
    SHELLEXECUTEINFOW setup{};
    setup.cbSize = static_cast<DWORD>(sizeof(setup));
    setup.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    setup.lpFile = path.c_str();
    setup.lpParameters =
        L"/SILENT /SP- /NORESTART /RESTARTEXITCODE=3010 /LANG=english /OSPLAYUPDATE=1";
    setup.lpDirectory = directory.c_str();
    setup.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&setup)) {
        const DWORD error = GetLastError();
        return error == ERROR_CANCELLED
                   ? static_cast<int>(error)
                   : alert(L"Windows could not start the Osplay update. Error " +
                               std::to_wstring(error) + L".",
                           error);
    }

    DWORD exit_code = ERROR_GEN_FAILURE;
    if (setup.hProcess == nullptr) {
        return alert(L"Windows did not return an Osplay setup process.", exit_code);
    }
    const bool finished = WaitForSingleObject(setup.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                          GetExitCodeProcess(setup.hProcess, &exit_code);
    CloseHandle(setup.hProcess);
    if (!finished) {
        return alert(L"Windows could not confirm whether the Osplay update finished.",
                     ERROR_GEN_FAILURE);
    }
    if (exit_code == kRestartRequired) {
        return alert(L"Restart Windows when convenient to finish updating Osplay.", exit_code,
                     MB_ICONINFORMATION);
    }
    // Inno Setup reports any installation errors itself.
    return static_cast<int>(exit_code);
}

bool matches_setup(HANDLE file, const void* expected, DWORD size) {
    LARGE_INTEGER actual_size{};
    if (!GetFileSizeEx(file, &actual_size) || actual_size.QuadPart != size) {
        return false;
    }
    const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (mapping == nullptr) {
        return false;
    }
    const void* bytes = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, size);
    const bool matches = bytes != nullptr && std::memcmp(bytes, expected, size) == 0;
    if (bytes != nullptr) {
        UnmapViewOfFile(bytes);
    }
    CloseHandle(mapping);
    return matches;
}

int extract_and_run(const std::wstring& directory, const void* bytes, DWORD size) {
    const std::wstring path = directory + L"\\Osplay-Setup.exe";
    const HANDLE output = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return alert(L"Could not create the temporary Osplay setup file. Error " +
                         std::to_wstring(error) + L".",
                     error);
    }
    DWORD written = 0;
    const bool extracted = WriteFile(output, bytes, size, &written, nullptr) && written == size;
    CloseHandle(output);
    if (!extracted) {
        DeleteFileW(path.c_str());
        return alert(L"Could not write the temporary Osplay setup file.", ERROR_WRITE_FAULT);
    }

    // Check the bytes after opening the setup for reading. Keep this handle open across the
    // UAC prompt and installation so the verified payload cannot be modified or replaced.
    const HANDLE locked = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    const int result = locked != INVALID_HANDLE_VALUE && matches_setup(locked, bytes, size)
                           ? run_setup(path, directory)
                           : alert(L"Could not verify the temporary Osplay setup file.",
                                   ERROR_INVALID_DATA);
    if (locked != INVALID_HANDLE_VALUE) {
        CloseHandle(locked);
    }
    DeleteFileW(path.c_str());
    return result;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(kSetupResource),
                                        MAKEINTRESOURCEW(10)); // RT_RCDATA
    const HGLOBAL payload = resource != nullptr ? LoadResource(instance, resource) : nullptr;
    const void* bytes = payload != nullptr ? LockResource(payload) : nullptr;
    const DWORD size = resource != nullptr ? SizeofResource(instance, resource) : 0;
    if (bytes == nullptr || size == 0) {
        return alert(L"The Osplay update is incomplete. Download it again.", ERROR_INVALID_DATA);
    }

    wchar_t temporary[MAX_PATH + 1]{};
    const DWORD length = GetTempPathW(static_cast<DWORD>(std::size(temporary)), temporary);
    GUID id{};
    wchar_t suffix[39]{};
    if (length == 0 || length >= std::size(temporary) || FAILED(CoCreateGuid(&id)) ||
        StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix))) == 0) {
        return alert(L"Could not find a temporary directory for the Osplay update.",
                     ERROR_PATH_NOT_FOUND);
    }
    const std::wstring directory = std::wstring(temporary) + L"Osplay-Update-" + suffix;
    if (!CreateDirectoryW(directory.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        return alert(L"Could not create the temporary Osplay update directory. Error " +
                         std::to_wstring(error) + L".",
                     error);
    }
    // Keep the staging directory at the same path while Windows opens the verified setup.
    const HANDLE lock = CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    const bool ready = lock != INVALID_HANDLE_VALUE &&
                       GetFileInformationByHandleEx(lock, FileAttributeTagInfo, &attributes,
                                                    static_cast<DWORD>(sizeof(attributes))) &&
                       (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
    const int result = ready ? extract_and_run(directory, bytes, size)
                             : alert(L"Could not verify the temporary Osplay update directory.",
                                     ERROR_INVALID_DATA);
    if (lock != INVALID_HANDLE_VALUE) {
        CloseHandle(lock);
    }
    RemoveDirectoryW(directory.c_str());
    return result;
}
