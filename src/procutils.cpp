#include "procutils.h"

#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include <QDir>
#include <QFileInfo>

namespace ProcUtils {

QString getProcessArchitecture(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return "Unknown";
    }
    BOOL wow64 = FALSE;
    const bool known = IsWow64Process(process, &wow64);
    CloseHandle(process);
    if (!known) {
        return "Unknown";
    }
    SYSTEM_INFO info;
    GetNativeSystemInfo(&info);
    return wow64 || info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? "x86" : "x64";
}

QString getProcessExecutablePath(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return {};
    }
    std::vector<wchar_t> path(32768);
    DWORD size = static_cast<DWORD>(path.size());
    BOOL success = QueryFullProcessImageNameW(process, 0, path.data(), &size);
    CloseHandle(process);
    return success ? QString::fromWCharArray(path.data(), size) : QString();
}

bool processHasVisibleTopLevelWindow(DWORD pid) {
    struct EnumData {
        DWORD targetPid;
        bool found = false;
    } data{pid};
    EnumWindows(
        [](HWND hwnd, LPARAM value) -> BOOL {
            auto* state = reinterpret_cast<EnumData*>(value);
            DWORD windowPid = 0;
            GetWindowThreadProcessId(hwnd, &windowPid);
            if (windowPid == state->targetPid && IsWindowVisible(hwnd) && GetAncestor(hwnd, GA_ROOT) == hwnd) {
                state->found = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&data)
    );
    return data.found;
}

bool isProcessElevated(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    BOOL success = GetTokenInformation(token, TokenElevation, &elevation, size, &size);
    CloseHandle(token);
    return success && elevation.TokenIsElevated != 0;
}

namespace {
template <typename T>
bool readRemote(HANDLE process, uintptr_t address, T* result) {
    SIZE_T read = 0;
    return ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), result, sizeof(T), &read) &&
           read == sizeof(T);
}

bool validRva(DWORD rva, size_t length, DWORD imageSize) {
    return rva != 0 && rva < imageSize && length <= imageSize - rva;
}

bool readRemoteName(HANDLE process, uintptr_t base, DWORD rva, DWORD imageSize, QString* name) {
    if (!validRva(rva, 1, imageSize)) {
        return false;
    }
    std::array<char, 128> bytes{};
    SIZE_T length = std::min<size_t>(bytes.size() - 1, imageSize - rva);
    SIZE_T read = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(base + rva), bytes.data(), length, &read) ||
        read != length) {
        length = std::min<size_t>(32, imageSize - rva);
        if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(base + rva), bytes.data(), length, &read) ||
            read != length) {
            return false;
        }
    }
    const char* end = static_cast<const char*>(std::memchr(bytes.data(), '\0', length));
    if (!end) {
        return false;
    }
    *name = QString::fromLatin1(bytes.data(), end - bytes.data());
    return true;
}

bool readExport(HANDLE process, HMODULE module, bool is64Bit, const QString& symbol, DWORD* rva, QString* forwarder) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(module);
    IMAGE_DOS_HEADER dos{};
    if (!readRemote(process, base, &dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        dos.e_lfanew > 4096) {
        return false;
    }
    const uintptr_t ntAddress = base + static_cast<DWORD>(dos.e_lfanew);
    DWORD imageSize = 0;
    IMAGE_DATA_DIRECTORY exportDirectory{};
    if (is64Bit) {
        IMAGE_NT_HEADERS64 header{};
        if (!readRemote(process, ntAddress, &header) || header.Signature != IMAGE_NT_SIGNATURE ||
            header.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            header.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT) {
            return false;
        }
        imageSize = header.OptionalHeader.SizeOfImage;
        exportDirectory = header.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    } else {
        IMAGE_NT_HEADERS32 header{};
        if (!readRemote(process, ntAddress, &header) || header.Signature != IMAGE_NT_SIGNATURE ||
            header.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
            header.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT) {
            return false;
        }
        imageSize = header.OptionalHeader.SizeOfImage;
        exportDirectory = header.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    }
    if (!imageSize || imageSize > 512 * 1024 * 1024 ||
        !validRva(exportDirectory.VirtualAddress, exportDirectory.Size, imageSize) ||
        exportDirectory.Size < sizeof(IMAGE_EXPORT_DIRECTORY)) {
        return false;
    }
    IMAGE_EXPORT_DIRECTORY exports{};
    if (!readRemote(process, base + exportDirectory.VirtualAddress, &exports) || !exports.NumberOfNames ||
        exports.NumberOfNames > 8192 || !exports.NumberOfFunctions || exports.NumberOfFunctions > 8192 ||
        !validRva(exports.AddressOfNames, exports.NumberOfNames * sizeof(DWORD), imageSize) ||
        !validRva(exports.AddressOfNameOrdinals, exports.NumberOfNames * sizeof(WORD), imageSize) ||
        !validRva(exports.AddressOfFunctions, exports.NumberOfFunctions * sizeof(DWORD), imageSize)) {
        return false;
    }
    std::vector<DWORD> names(exports.NumberOfNames);
    std::vector<WORD> ordinals(exports.NumberOfNames);
    std::vector<DWORD> functions(exports.NumberOfFunctions);
    SIZE_T read = 0;
    if (!ReadProcessMemory(
            process,
            reinterpret_cast<LPCVOID>(base + exports.AddressOfNames),
            names.data(),
            names.size() * sizeof(DWORD),
            &read
        ) ||
        read != names.size() * sizeof(DWORD) ||
        !ReadProcessMemory(
            process,
            reinterpret_cast<LPCVOID>(base + exports.AddressOfNameOrdinals),
            ordinals.data(),
            ordinals.size() * sizeof(WORD),
            &read
        ) ||
        read != ordinals.size() * sizeof(WORD) ||
        !ReadProcessMemory(
            process,
            reinterpret_cast<LPCVOID>(base + exports.AddressOfFunctions),
            functions.data(),
            functions.size() * sizeof(DWORD),
            &read
        ) ||
        read != functions.size() * sizeof(DWORD)) {
        return false;
    }
    for (DWORD i = 0; i < exports.NumberOfNames; ++i) {
        QString name;
        if (!readRemoteName(process, base, names[i], imageSize, &name) || name != symbol) {
            continue;
        }
        if (ordinals[i] >= exports.NumberOfFunctions || !validRva(functions[ordinals[i]], 1, imageSize)) {
            return false;
        }
        *rva = functions[ordinals[i]];
        forwarder->clear();
        if (*rva >= exportDirectory.VirtualAddress && *rva - exportDirectory.VirtualAddress < exportDirectory.Size &&
            !readRemoteName(process, base, *rva, imageSize, forwarder)) {
            return false;
        }
        return true;
    }
    return false;
}

QString normalizedPath(const QString& path) {
    QString result = QDir::fromNativeSeparators(path);
    if (result.startsWith("//?/UNC/", Qt::CaseInsensitive)) {
        result = "//" + result.mid(8);
    } else if (result.startsWith("//?/", Qt::CaseInsensitive)) {
        result.remove(0, 4);
    }
    return QDir::cleanPath(result).toCaseFolded();
}

bool sameModuleFile(const QString& firstPath, const QString& secondPath) {
    if (normalizedPath(firstPath) == normalizedPath(secondPath)) {
        return true;
    }
    const QString firstCanonical = QFileInfo(firstPath).canonicalFilePath();
    const QString secondCanonical = QFileInfo(secondPath).canonicalFilePath();
    return !firstCanonical.isEmpty() && !secondCanonical.isEmpty() &&
           normalizedPath(firstCanonical) == normalizedPath(secondCanonical);
}

bool resolveRemoteExport(
    HANDLE process,
    HMODULE module,
    bool is64Bit,
    const QString& symbol,
    FARPROC* address,
    int depth
);
}  // namespace

bool getRemoteModuleBase(HANDLE process, const QString& pathOrName, bool is64Bit, bool exactPath, HMODULE* module) {
    std::vector<HMODULE> modules(128);
    DWORD needed = 0;
    for (;;) {
        if (!EnumProcessModulesEx(
                process,
                modules.data(),
                static_cast<DWORD>(modules.size() * sizeof(HMODULE)),
                &needed,
                is64Bit ? LIST_MODULES_64BIT : LIST_MODULES_32BIT
            )) {
            return false;
        }
        if (needed <= modules.size() * sizeof(HMODULE)) {
            break;
        }
        if (needed > 8192 * sizeof(HMODULE)) {
            return false;
        }
        modules.resize((needed + sizeof(HMODULE) - 1) / sizeof(HMODULE));
    }
    const QString expected = exactPath ? normalizedPath(pathOrName) : QFileInfo(pathOrName).fileName().toCaseFolded();
    for (DWORD i = 0; i < needed / sizeof(HMODULE); ++i) {
        wchar_t path[32768];
        DWORD length = GetModuleFileNameExW(process, modules[i], path, 32768);
        if (!length || length >= 32768) {
            continue;
        }
        const QString name = QString::fromWCharArray(path, length);
        if ((exactPath ? normalizedPath(name) : QFileInfo(name).fileName().toCaseFolded()) == expected) {
            *module = modules[i];
            return true;
        }
    }
    return false;
}

namespace {
bool resolveRemoteExport(
    HANDLE process,
    HMODULE module,
    bool is64Bit,
    const QString& symbol,
    FARPROC* address,
    int depth
) {
    if (depth > 8 || symbol.startsWith('#')) {
        return false;
    }
    DWORD rva = 0;
    QString forwarder;
    if (!readExport(process, module, is64Bit, symbol, &rva, &forwarder)) {
        return false;
    }
    if (forwarder.isEmpty()) {
        uintptr_t remoteAddress = reinterpret_cast<uintptr_t>(module) + rva;
        MEMORY_BASIC_INFORMATION page{};
        if (!VirtualQueryEx(process, reinterpret_cast<LPCVOID>(remoteAddress), &page, sizeof(page)) ||
            page.State != MEM_COMMIT || (page.Protect & PAGE_GUARD) ||
            (page.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ==
                0) {
            return false;
        }
        *address = reinterpret_cast<FARPROC>(remoteAddress);
        return true;
    }
    qsizetype dot = forwarder.lastIndexOf('.');
    if (dot <= 0 || dot + 1 == forwarder.size()) {
        return false;
    }
    QString moduleName = forwarder.left(dot);
    if (moduleName.startsWith("api-ms-win-", Qt::CaseInsensitive) ||
        moduleName.startsWith("ext-ms-win-", Qt::CaseInsensitive)) {
        moduleName = "kernelbase";
    }
    if (!moduleName.endsWith(".dll", Qt::CaseInsensitive)) {
        moduleName += ".dll";
    }
    HMODULE forwardedModule = nullptr;
    if (!getRemoteModuleBase(process, moduleName, is64Bit, false, &forwardedModule)) {
        return false;
    }
    return resolveRemoteExport(process, forwardedModule, is64Bit, forwarder.mid(dot + 1), address, depth + 1);
}
}  // namespace

bool getRemoteExportAddress(HANDLE process, HMODULE module, bool is64Bit, const char* symbol, FARPROC* address) {
    return resolveRemoteExport(process, module, is64Bit, QString::fromLatin1(symbol), address, 0);
}

bool findLoadedModule(HANDLE process, const QString& expectedPath, DWORD loadLibraryResult, HMODULE* module) {
    if (!loadLibraryResult) {
        return false;
    }
    const DWORD pid = GetProcessId(process);
    if (!pid) {
        return false;
    }
    for (int attempt = 0; attempt < 10; ++attempt) {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snapshot == INVALID_HANDLE_VALUE) {
            DWORD error = GetLastError();
            if (error != ERROR_BAD_LENGTH) {
                return false;
            }
            Sleep(10);
            continue;
        }
        MODULEENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        HMODULE match = nullptr;
        bool ambiguous = false;
        if (Module32FirstW(snapshot, &entry)) {
            do {
                if (static_cast<DWORD>(reinterpret_cast<uintptr_t>(entry.modBaseAddr)) == loadLibraryResult &&
                    sameModuleFile(expectedPath, QString::fromWCharArray(entry.szExePath))) {
                    if (match && match != entry.hModule) {
                        ambiguous = true;
                    } else {
                        match = entry.hModule;
                    }
                }
            } while (Module32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
        if (ambiguous) {
            return false;
        }
        if (match) {
            *module = match;
            return true;
        }
        Sleep(10);
    }
    return false;
}

bool getRemoteKernel32Address(HANDLE process, bool is64Bit, const char* symbol, FARPROC* address) {
    HMODULE kernel32 = nullptr;
    return getRemoteModuleBase(process, "kernel32.dll", is64Bit, false, &kernel32) &&
           getRemoteExportAddress(process, kernel32, is64Bit, symbol, address);
}

}  // namespace ProcUtils
