#include "windowhider.h"

#include <functional>
#include <memory>
#include <thread>

#include <psapi.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include "procutils.h"
#include "tempfile.h"

namespace {
constexpr DWORD kThreadTimeoutMs = 5000;

struct HandleCloser {
    void operator()(HANDLE handle) const {
        if (handle && handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

class RemoteBuffer {
   public:
    RemoteBuffer(HANDLE process, SIZE_T size) : m_process(process) {
        m_address = VirtualAllocEx(process, nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    ~RemoteBuffer() { reset(); }
    void reset() {
        if (m_address) {
            VirtualFreeEx(m_process, m_address, 0, MEM_RELEASE);
            m_address = nullptr;
        }
    }
    RemoteBuffer(const RemoteBuffer&) = delete;
    RemoteBuffer& operator=(const RemoteBuffer&) = delete;
    void* address() const { return m_address; }
    void* release() {
        void* address = m_address;
        m_address = nullptr;
        return address;
    }

   private:
    HANDLE m_process;
    void* m_address = nullptr;
};

QString windowsError(DWORD code) {
    wchar_t* message = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        code,
        0,
        reinterpret_cast<LPWSTR>(&message),
        0,
        nullptr
    );
    QString result =
        length ? QString::fromWCharArray(message, length).trimmed() : QString("Windows error %1").arg(code);
    if (message) {
        LocalFree(message);
    }
    return result;
}

void setError(QString* destination, const QString& message) {
    if (destination) {
        *destination = message;
    }
}

bool sameProcess(HANDLE expected, HANDLE actual) {
    using Compare = BOOL(WINAPI*)(HANDLE, HANDLE);
    static const Compare compare = []() -> Compare {
        HMODULE kernelbase = GetModuleHandleW(L"KernelBase.dll");
        return kernelbase ? reinterpret_cast<Compare>(GetProcAddress(kernelbase, "CompareObjectHandles")) : nullptr;
    }();
    return compare && compare(expected, actual);
}

bool requestUnload(
    HANDLE process,
    FARPROC address,
    HMODULE module,
    const std::shared_ptr<TempFile>& temporaryFile,
    bool waitForUnload = false
);

// The detached waiter owns a timed-out thread's input buffer until it is no longer in use.
void retireAfterThread(
    UniqueHandle& process,
    UniqueHandle& thread,
    RemoteBuffer& buffer,
    const std::shared_ptr<TempFile>& temporaryFile,
    const std::function<void(HANDLE, HANDLE)>& onFinished
) {
    HANDLE processHandle = process.release();
    HANDLE threadHandle = thread.release();
    void* address = buffer.release();
    try {
        std::thread([processHandle, threadHandle, address, temporaryFile, onFinished]() {
            WaitForSingleObject(threadHandle, INFINITE);
            if (onFinished) {
                onFinished(processHandle, threadHandle);
            }
            VirtualFreeEx(processHandle, address, 0, MEM_RELEASE);
            CloseHandle(threadHandle);
            CloseHandle(processHandle);
        }).detach();
    } catch (...) {
        // If no waiter can start, the buffer and payload must survive until the target exits.
        if (temporaryFile) {
            temporaryFile->retain();
        }
        CloseHandle(threadHandle);
        CloseHandle(processHandle);
    }
}

bool awaitThread(
    UniqueHandle& process,
    UniqueHandle& thread,
    RemoteBuffer& buffer,
    const std::shared_ptr<TempFile>& temporaryFile,
    QString* errorMessage,
    const std::function<void(HANDLE, HANDLE)>& onFinished = {}
) {
    DWORD outcome = WaitForSingleObject(thread.get(), kThreadTimeoutMs);
    if (outcome == WAIT_OBJECT_0) {
        return true;
    }
    if (outcome == WAIT_TIMEOUT) {
        setError(errorMessage, "Target process did not respond within five seconds; the operation may still complete");
    } else {
        setError(errorMessage, QString("Failed to wait for target process: %1").arg(windowsError(GetLastError())));
    }
    retireAfterThread(process, thread, buffer, temporaryFile, onFinished);
    return false;
}

QString payloadPath(bool is64Bit) {
    return QDir(QCoreApplication::applicationDirPath()).filePath(is64Bit ? "Invisibilis64.dll" : "Invisibilis32.dll");
}

bool requestUnload(
    HANDLE process,
    FARPROC address,
    HMODULE module,
    const std::shared_ptr<TempFile>& temporaryFile,
    bool waitForUnload
) {
    UniqueHandle thread(
        CreateRemoteThread(process, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(address), module, 0, nullptr)
    );
    if (!thread) {
        if (temporaryFile) {
            temporaryFile->retain();
        }
        return false;
    }
    DWORD outcome = WaitForSingleObject(thread.get(), waitForUnload ? INFINITE : kThreadTimeoutMs);
    if (outcome == WAIT_OBJECT_0) {
        DWORD result = 0;
        bool unloaded = GetExitCodeThread(thread.get(), &result) && result != 0;
        if (!unloaded && temporaryFile) {
            temporaryFile->retain();
        }
        return unloaded;
    }
    if (outcome != WAIT_TIMEOUT) {
        if (temporaryFile) {
            temporaryFile->retain();
        }
        return false;
    }
    HANDLE threadHandle = thread.release();
    try {
        std::thread([threadHandle, temporaryFile]() {
            WaitForSingleObject(threadHandle, INFINITE);
            DWORD result = 0;
            if ((!GetExitCodeThread(threadHandle, &result) || result == 0) && temporaryFile) {
                temporaryFile->retain();
            }
            CloseHandle(threadHandle);
        }).detach();
    } catch (...) {
        if (temporaryFile) {
            temporaryFile->retain();
        }
        CloseHandle(threadHandle);
        return false;
    }
    return false;
}

bool locateLoadedPayload(HANDLE process, const QString& dllPath, bool is64Bit, DWORD loadResult, HMODULE* module) {
    if (ProcUtils::findLoadedModule(process, dllPath, loadResult, module)) {
        return true;
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (ProcUtils::getRemoteModuleBase(process, dllPath, is64Bit, true, module) &&
            static_cast<DWORD>(reinterpret_cast<uintptr_t>(*module)) == loadResult) {
            return true;
        }
        Sleep(20);
    }
    return false;
}

bool executeRemoteOperation(
    UniqueHandle& ownedProcess,
    bool is64Bit,
    const QString& sourcePath,
    IpcUtils::OperationParams* params,
    WindowHider::Options options,
    QString* errorMessage
) {
    std::shared_ptr<TempFile> temporaryFile;
    QString dllPath = sourcePath;
    if (options.randomizeDllFileName) {
        if (ProcUtils::isProcessElevated(GetCurrentProcess())) {
            setError(errorMessage, "Disable randomized DLL filenames when running Evanesco as administrator");
            return false;
        }
        temporaryFile = std::make_shared<TempFile>(sourcePath);
        if (!temporaryFile->isValid()) {
            setError(
                errorMessage,
                QString("Could not create a temporary payload copy: %1").arg(windowsError(temporaryFile->errorCode()))
            );
            return false;
        }
        dllPath = temporaryFile->path();
    }

    FARPROC loadAddress = nullptr;
    FARPROC freeAddress = nullptr;
    if (!ProcUtils::getRemoteKernel32Address(ownedProcess.get(), is64Bit, "LoadLibraryW", &loadAddress) ||
        !ProcUtils::getRemoteKernel32Address(ownedProcess.get(), is64Bit, "FreeLibrary", &freeAddress)) {
        setError(errorMessage, "Could not locate DLL loader functions in the target process");
        return false;
    }

    QString nativePath = QDir::toNativeSeparators(dllPath);
    const SIZE_T pathSize = (static_cast<SIZE_T>(nativePath.size()) + 1) * sizeof(wchar_t);
    RemoteBuffer remotePath(ownedProcess.get(), pathSize);
    if (!remotePath.address() ||
        !WriteProcessMemory(ownedProcess.get(), remotePath.address(), nativePath.utf16(), pathSize, nullptr)) {
        setError(errorMessage, QString("Could not send payload path to target: %1").arg(windowsError(GetLastError())));
        return false;
    }

    UniqueHandle loadThread(CreateRemoteThread(
        ownedProcess.get(),
        nullptr,
        0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(loadAddress),
        remotePath.address(),
        0,
        nullptr
    ));
    if (!loadThread) {
        setError(errorMessage, QString("Could not load payload in target: %1").arg(windowsError(GetLastError())));
        return false;
    }
    auto unloadLatePayload = [dllPath, is64Bit, freeAddress, temporaryFile](HANDLE process, HANDLE thread) {
        DWORD loadResult = 0;
        HMODULE module = nullptr;
        bool known = GetExitCodeThread(thread, &loadResult);
        if (known && loadResult != 0 && locateLoadedPayload(process, dllPath, is64Bit, loadResult, &module)) {
            requestUnload(process, freeAddress, module, temporaryFile, true);
        } else if (temporaryFile && (!known || loadResult != 0)) {
            temporaryFile->retain();
        }
    };
    if (!awaitThread(ownedProcess, loadThread, remotePath, temporaryFile, errorMessage, unloadLatePayload)) {
        return false;
    }
    remotePath.reset();
    DWORD loadResult = 0;
    if (!GetExitCodeThread(loadThread.get(), &loadResult)) {
        setError(errorMessage, QString("Could not read payload load result: %1").arg(windowsError(GetLastError())));
        if (temporaryFile) {
            temporaryFile->retain();
        }
        return false;
    }
    if (loadResult == 0) {
        setError(errorMessage, "Target process could not load the Invisibilis payload");
        return false;
    }
    HMODULE remoteModule = nullptr;
    if (!locateLoadedPayload(ownedProcess.get(), dllPath, is64Bit, loadResult, &remoteModule)) {
        setError(errorMessage, "Payload loaded but could not be located; close the target process to unload it");
        if (temporaryFile) {
            temporaryFile->retain();
        }
        return false;
    }

    FARPROC executeAddress = nullptr;
    if (!ProcUtils::getRemoteExportAddress(
            ownedProcess.get(), remoteModule, is64Bit, "InvisibilisExecute", &executeAddress
        )) {
        setError(errorMessage, "Target process loaded an incompatible Invisibilis payload");
        requestUnload(ownedProcess.get(), freeAddress, remoteModule, temporaryFile);
        return false;
    }

    RemoteBuffer remoteParams(ownedProcess.get(), sizeof(*params));
    if (!remoteParams.address() ||
        !WriteProcessMemory(ownedProcess.get(), remoteParams.address(), params, sizeof(*params), nullptr)) {
        setError(errorMessage, QString("Could not send operation to target: %1").arg(windowsError(GetLastError())));
        requestUnload(ownedProcess.get(), freeAddress, remoteModule, temporaryFile);
        return false;
    }
    UniqueHandle operationThread(CreateRemoteThread(
        ownedProcess.get(),
        nullptr,
        0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(executeAddress),
        remoteParams.address(),
        0,
        nullptr
    ));
    if (!operationThread) {
        setError(errorMessage, QString("Could not start operation in target: %1").arg(windowsError(GetLastError())));
        requestUnload(ownedProcess.get(), freeAddress, remoteModule, temporaryFile);
        return false;
    }
    if (!awaitThread(ownedProcess, operationThread, remoteParams, temporaryFile, errorMessage)) {
        return false;
    }

    IpcUtils::OperationParams result{};
    if (!ReadProcessMemory(ownedProcess.get(), remoteParams.address(), &result, sizeof(result), nullptr) ||
        result.version != params->version || result.target != params->target || result.operation != params->operation ||
        result.processId != params->processId || result.windowHandle != params->windowHandle ||
        result.succeeded > 100000 || result.failed > 100000) {
        setError(errorMessage, "Target process did not return a valid operation result");
        return false;
    }
    if (result.failed || !result.succeeded) {
        QString details = result.errorCode ? windowsError(result.errorCode) : QString("No windows could be changed");
        setError(
            errorMessage,
            QString("%1 window(s) changed, %2 failed: %3").arg(result.succeeded).arg(result.failed).arg(details)
        );
        return false;
    }
    return true;
}
}  // namespace

bool WindowHider::HideProcessWindows(DWORD pid, Options options, QString* errorMessage, HANDLE expectedProcess) {
    return performWindowOperation(
        pid, nullptr, IpcUtils::Target::Process, IpcUtils::Operation::Hide, options, errorMessage, expectedProcess
    );
}

bool WindowHider::HideWindow(HWND hwnd, Options options, QString* errorMessage, DWORD expectedProcessId) {
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(hwnd, &pid)) {
        setError(errorMessage, "Window handle is no longer valid");
        return false;
    }
    if (expectedProcessId && pid != expectedProcessId) {
        setError(errorMessage, "Window now belongs to another process; refresh the list");
        return false;
    }
    return performWindowOperation(
        pid, hwnd, IpcUtils::Target::Window, IpcUtils::Operation::Hide, options, errorMessage, nullptr
    );
}

bool WindowHider::UnhideProcessWindows(DWORD pid, Options options, QString* errorMessage) {
    return performWindowOperation(
        pid, nullptr, IpcUtils::Target::Process, IpcUtils::Operation::Unhide, options, errorMessage, nullptr
    );
}

bool WindowHider::UnhideWindow(HWND hwnd, Options options, QString* errorMessage, DWORD expectedProcessId) {
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(hwnd, &pid)) {
        setError(errorMessage, "Window handle is no longer valid");
        return false;
    }
    if (expectedProcessId && pid != expectedProcessId) {
        setError(errorMessage, "Window now belongs to another process; refresh the list");
        return false;
    }
    return performWindowOperation(
        pid, hwnd, IpcUtils::Target::Window, IpcUtils::Operation::Unhide, options, errorMessage, nullptr
    );
}

bool WindowHider::performWindowOperation(
    DWORD pid,
    HWND hwnd,
    IpcUtils::Target target,
    IpcUtils::Operation operation,
    Options options,
    QString* errorMessage,
    HANDLE expectedProcess
) {
    if (errorMessage) {
        errorMessage->clear();
    }
    if (!pid) {
        setError(errorMessage, "Invalid process ID");
        return false;
    }
    UniqueHandle process(OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE,
        pid
    ));
    if (!process) {
        setError(errorMessage, QString("Could not open target process: %1").arg(windowsError(GetLastError())));
        return false;
    }
    if (expectedProcess && !sameProcess(expectedProcess, process.get())) {
        setError(errorMessage, "Detected process exited or its ID now belongs to another process");
        return false;
    }
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process.get(), &exitCode) || exitCode != STILL_ACTIVE) {
        setError(errorMessage, "Target process is not running");
        return false;
    }

    SYSTEM_INFO systemInfo;
    GetNativeSystemInfo(&systemInfo);
    if (systemInfo.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64) {
        setError(errorMessage, "This Windows architecture is not supported");
        return false;
    }
    BOOL isWow64 = FALSE;
    if (!IsWow64Process(process.get(), &isWow64)) {
        setError(
            errorMessage, QString("Could not determine target architecture: %1").arg(windowsError(GetLastError()))
        );
        return false;
    }
    const bool is64Bit = !isWow64;
    const QString dllPath = payloadPath(is64Bit);
    if (!QFileInfo::exists(dllPath)) {
        setError(errorMessage, QString("Invisibilis payload not found: %1").arg(dllPath));
        return false;
    }

    IpcUtils::OperationParams params{};
    params.version = IpcUtils::kProtocolVersion;
    params.target = target;
    params.operation = operation;
    params.hideTaskbarIcon = options.hideTaskbarIcon;
    params.processId = pid;
    params.windowHandle = reinterpret_cast<quintptr>(hwnd);
    return executeRemoteOperation(process, is64Bit, dllPath, &params, options, errorMessage);
}
