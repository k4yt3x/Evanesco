#pragma once

#include <windows.h>

#include <QString>

namespace ProcUtils {
QString getProcessArchitecture(DWORD pid);
QString getProcessExecutablePath(DWORD pid);
bool processHasVisibleTopLevelWindow(DWORD pid);
bool isProcessElevated(HANDLE hProcess);

bool getRemoteExportAddress(HANDLE process, HMODULE module, bool is64Bit, const char* symbol, FARPROC* address);
bool getRemoteModuleBase(
    HANDLE process,
    const QString& modulePathOrName,
    bool is64Bit,
    bool exactPath,
    HMODULE* module
);
bool findLoadedModule(HANDLE process, const QString& expectedPath, DWORD loadLibraryResult, HMODULE* module);
bool getRemoteKernel32Address(HANDLE process, bool is64Bit, const char* symbol, FARPROC* address);
}  // namespace ProcUtils
