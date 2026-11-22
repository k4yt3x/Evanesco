#include <windows.h>

#include <cwchar>

#include "ipcutils.h"

namespace {
HMODULE g_module = nullptr;
constexpr wchar_t kOriginalAffinity[] = L"Evanesco.OriginalAffinity.v1";
constexpr wchar_t kOriginalToolWindow[] = L"Evanesco.OriginalToolWindow.v1";

HANDLE encodeValue(DWORD value) {
    return reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(value) + 1);
}

DWORD decodeValue(HANDLE value) {
    return static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(value) - 1);
}

bool changeWindow(HWND hwnd, IpcUtils::OperationParams* params) {
    DWORD owner = 0;
    if (!IsWindow(hwnd) || !GetWindowThreadProcessId(hwnd, &owner) || owner != GetCurrentProcessId() ||
        GetAncestor(hwnd, GA_ROOT) != hwnd) {
        params->errorCode = ERROR_INVALID_WINDOW_HANDLE;
        return false;
    }

    if (params->operation == IpcUtils::Operation::Hide) {
        HANDLE savedAffinity = GetPropW(hwnd, kOriginalAffinity);
        bool savedNow = false;
        if (!savedAffinity) {
            DWORD affinity = 0;
            if (!GetWindowDisplayAffinity(hwnd, &affinity)) {
                params->errorCode = GetLastError();
                return false;
            }
            if (!SetPropW(hwnd, kOriginalAffinity, encodeValue(affinity))) {
                params->errorCode = GetLastError();
                return false;
            }
            savedNow = true;
        }
        if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
            params->errorCode = GetLastError();
            if (savedNow) {
                RemovePropW(hwnd, kOriginalAffinity);
            }
            return false;
        }

        if (params->hideTaskbarIcon) {
            SetLastError(ERROR_SUCCESS);
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if (!style && GetLastError() != ERROR_SUCCESS) {
                params->errorCode = GetLastError();
                return false;
            }
            if (!GetPropW(hwnd, kOriginalToolWindow) &&
                !SetPropW(hwnd, kOriginalToolWindow, encodeValue((style & WS_EX_TOOLWINDOW) != 0))) {
                params->errorCode = GetLastError();
                return false;
            }
            SetLastError(ERROR_SUCCESS);
            if (!SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_TOOLWINDOW) && GetLastError() != ERROR_SUCCESS) {
                params->errorCode = GetLastError();
                return false;
            }
        }
    } else {
        HANDLE savedAffinity = GetPropW(hwnd, kOriginalAffinity);
        DWORD restoreAffinity = savedAffinity ? decodeValue(savedAffinity) : WDA_NONE;
        if (!SetWindowDisplayAffinity(hwnd, restoreAffinity)) {
            params->errorCode = GetLastError();
            return false;
        }
        HANDLE savedStyle = GetPropW(hwnd, kOriginalToolWindow);
        if (savedStyle) {
            SetLastError(ERROR_SUCCESS);
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if (!style && GetLastError() != ERROR_SUCCESS) {
                params->errorCode = GetLastError();
                return false;
            }
            LONG_PTR originalStyle = decodeValue(savedStyle) ? (style | WS_EX_TOOLWINDOW) : (style & ~WS_EX_TOOLWINDOW);
            SetLastError(ERROR_SUCCESS);
            if (!SetWindowLongPtrW(hwnd, GWL_EXSTYLE, originalStyle) && GetLastError() != ERROR_SUCCESS) {
                params->errorCode = GetLastError();
                return false;
            }
            RemovePropW(hwnd, kOriginalToolWindow);
        }
        if (savedAffinity) {
            RemovePropW(hwnd, kOriginalAffinity);
        }
    }
    return true;
}

BOOL CALLBACK visitWindow(HWND hwnd, LPARAM context) {
    auto* params = reinterpret_cast<IpcUtils::OperationParams*>(context);
    DWORD owner = 0;
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner != params->processId || GetAncestor(hwnd, GA_ROOT) != hwnd) {
        return TRUE;
    }

    if (changeWindow(hwnd, params)) {
        ++params->succeeded;
    } else {
        ++params->failed;
    }
    return TRUE;
}

void runRequest(IpcUtils::OperationParams* params) {
    if (params->target == IpcUtils::Target::Window) {
        HWND hwnd = reinterpret_cast<HWND>(static_cast<ULONG_PTR>(params->windowHandle));
        if (changeWindow(hwnd, params)) {
            ++params->succeeded;
        } else {
            ++params->failed;
        }
    } else if (params->target == IpcUtils::Target::Process) {
        if (!EnumWindows(visitWindow, reinterpret_cast<LPARAM>(params))) {
            params->errorCode = GetLastError();
            ++params->failed;
        }
        if (params->succeeded == 0 && params->failed == 0) {
            params->errorCode = ERROR_NOT_FOUND;
        }
    } else {
        params->errorCode = ERROR_INVALID_PARAMETER;
    }
}
}  // namespace

extern "C" __declspec(dllexport) DWORD WINAPI InvisibilisExecute(void* data) {
    auto* params = static_cast<IpcUtils::OperationParams*>(data);
    if (params && params->version == IpcUtils::kProtocolVersion && params->processId == GetCurrentProcessId() &&
        (params->operation == IpcUtils::Operation::Hide || params->operation == IpcUtils::Operation::Unhide)) {
        params->succeeded = 0;
        params->failed = 0;
        params->errorCode = ERROR_SUCCESS;
        wchar_t mutexName[64];
        if (swprintf_s(mutexName, _countof(mutexName), L"Local\\Evanesco.Operation.%lu", params->processId) < 0) {
            params->errorCode = ERROR_INVALID_PARAMETER;
            ++params->failed;
        } else {
            HANDLE mutex = CreateMutexW(nullptr, FALSE, mutexName);
            if (!mutex) {
                params->errorCode = GetLastError();
                ++params->failed;
            } else {
                DWORD waitResult = WaitForSingleObject(mutex, 15000);
                if (waitResult == WAIT_OBJECT_0 || waitResult == WAIT_ABANDONED) {
                    runRequest(params);
                    if (!ReleaseMutex(mutex)) {
                        params->errorCode = GetLastError();
                        ++params->failed;
                    }
                } else {
                    params->errorCode = waitResult == WAIT_TIMEOUT ? WAIT_TIMEOUT : GetLastError();
                    ++params->failed;
                }
                CloseHandle(mutex);
            }
        }
    }

    FreeLibraryAndExitThread(g_module, 0);
    return 0;
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}
