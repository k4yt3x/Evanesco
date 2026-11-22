#pragma once

#include <windows.h>

#include <QString>

#include "ipcutils.h"

class WindowHider {
   public:
    struct Options {
        bool hideTaskbarIcon = false;
        bool randomizeDllFileName = false;
    };

    static bool HideProcessWindows(
        DWORD processId,
        Options options,
        QString* errorMessage = nullptr,
        HANDLE expectedProcess = nullptr
    );
    static bool
    HideWindow(HWND windowHandle, Options options, QString* errorMessage = nullptr, DWORD expectedProcessId = 0);
    static bool UnhideProcessWindows(DWORD processId, Options options, QString* errorMessage = nullptr);
    static bool
    UnhideWindow(HWND windowHandle, Options options, QString* errorMessage = nullptr, DWORD expectedProcessId = 0);

   private:
    static bool performWindowOperation(
        DWORD processId,
        HWND windowHandle,
        IpcUtils::Target target,
        IpcUtils::Operation operation,
        Options options,
        QString* errorMessage,
        HANDLE expectedProcess
    );
};
