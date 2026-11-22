// clang-format off
#include <windows.h>
#include <psapi.h>
// clang-format on

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>

#include "procutils.h"
#include "windowhider.h"

namespace {
constexpr UINT kReadAffinity = WM_APP + 1;
constexpr UINT kReadToolWindow = WM_APP + 2;
constexpr UINT kSetMonitorAffinity = WM_APP + 3;
constexpr UINT kSetOriginalToolWindow = WM_APP + 4;

bool check(bool condition, const QString& explanation) {
    if (!condition) {
        QTextStream(stderr) << explanation << Qt::endl;
    }
    return condition;
}

int query(HWND window, UINT message) {
    DWORD_PTR value = 0;
    if (!SendMessageTimeoutW(window, message, 0, 0, SMTO_ABORTIFHUNG, 3000, &value)) {
        return -2;
    }
    return static_cast<int>(value);
}

bool runCommand(
    const QString& executable,
    const QStringList& arguments,
    bool expectedSuccess,
    bool withoutGuiPlugin = false
) {
    QProcess command;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(
        "QT_QPA_PLATFORM_PLUGIN_PATH",
        withoutGuiPlugin ? "C:/no-such-qt-plugins" : QLibraryInfo::path(QLibraryInfo::PluginsPath)
    );
    if (withoutGuiPlugin) {
        environment.insert("QT_QPA_PLATFORM", "missing-platform-plugin");
    }
    command.setProcessEnvironment(environment);
    command.start(executable, arguments);
    if (!command.waitForFinished(15000)) {
        return check(false, "Command timed out: " + arguments.join(' '));
    }
    const bool success = command.exitStatus() == QProcess::NormalExit && command.exitCode() == 0;
    if (success != expectedSuccess) {
        return check(
            false,
            QString("Command failed unexpectedly: %1 [%2]")
                .arg(arguments.join(' '), QString::fromUtf8(command.readAllStandardError()))
        );
    }
    if (!success && command.readAllStandardError().isEmpty()) {
        return check(false, "Command did not report its error on stderr");
    }
    return true;
}
}  // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    if (argc != 2) {
        return check(false, "Pass the target executable path") ? 0 : 1;
    }

    QTemporaryDir testDir(QDir::current().filePath("evanesco-test-XXXXXX"));
    if (!testDir.isValid()) {
        return 1;
    }

    QProcess target;
    target.setWorkingDirectory(testDir.path());
    target.start(QString::fromLocal8Bit(argv[1]));
    if (!check(target.waitForStarted(5000), "Could not start test target") ||
        !check(target.waitForReadyRead(5000), "Target did not provide its windows")) {
        return 1;
    }
    const QStringList fields = QString::fromUtf8(target.readLine()).simplified().split(' ');
    if (!check(fields.size() == 3, "Target did not return PID and two handles")) {
        target.kill();
        target.waitForFinished();
        return 1;
    }
    bool pidOk = false;
    bool firstOk = false;
    bool secondOk = false;
    const DWORD pid = fields[0].toULong(&pidOk);
    const HWND first = reinterpret_cast<HWND>(fields[1].toULongLong(&firstOk, 16));
    const HWND second = reinterpret_cast<HWND>(fields[2].toULongLong(&secondOk, 16));
    bool success = check(pidOk && firstOk && secondOk && pid, "Invalid target identity");
    const int firstAffinity = query(first, kReadAffinity);
    if (firstAffinity < 0) {
        QTextStream(stderr) << "Desktop affinity is unavailable in this session" << Qt::endl;
        PostMessageW(first, WM_CLOSE, 0, 0);
        target.waitForFinished(5000);
        return 77;
    }
    success &=
        check(firstAffinity == WDA_NONE && query(second, kReadAffinity) == WDA_NONE, "Unexpected initial affinity");
    HANDLE inspectedProcess = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (check(inspectedProcess != nullptr, "Could not inspect the test target's modules")) {
        BOOL wow64 = FALSE;
        HMODULE targetModule = nullptr;
        wchar_t modulePath[32768];
        const QString moduleName = QFileInfo(QString::fromLocal8Bit(argv[1])).fileName();
        if (check(
                IsWow64Process(inspectedProcess, &wow64) &&
                    ProcUtils::getRemoteModuleBase(inspectedProcess, moduleName, !wow64, false, &targetModule) &&
                    GetModuleFileNameExW(inspectedProcess, targetModule, modulePath, 32768) != 0,
                "Could not locate the test target module"
            )) {
            HMODULE located = nullptr;
            const DWORD moduleLow32 = static_cast<DWORD>(reinterpret_cast<uintptr_t>(targetModule));
            success &= check(
                !ProcUtils::findLoadedModule(
                    inspectedProcess, QDir(testDir.path()).filePath("wrong-module.dll"), moduleLow32, &located
                ),
                "Module lookup accepted an unrelated module with the same address hint"
            );
            success &= check(
                ProcUtils::findLoadedModule(
                    inspectedProcess, QString::fromWCharArray(modulePath), moduleLow32, &located
                ) && located == targetModule,
                "Module lookup rejected the actual loaded module"
            );
        } else {
            success = false;
        }
        CloseHandle(inspectedProcess);
    } else {
        success = false;
    }

    QString error;
    const WindowHider::Options normal{};
    const WindowHider::Options withTaskbar{true, false};
    const WindowHider::Options randomized{false, true};
    success &= check(
        !WindowHider::HideProcessWindows(pid, normal, &error, GetCurrentProcess()) &&
            query(first, kReadAffinity) == WDA_NONE && query(second, kReadAffinity) == WDA_NONE,
        "Mismatched process identity was not rejected before hiding windows"
    );
    success &= check(
        !WindowHider::HideWindow(first, normal, &error, pid + 1) && query(first, kReadAffinity) == WDA_NONE,
        "Mismatched window owner was not rejected"
    );
    success &= check(WindowHider::HideWindow(first, normal, &error), "HideWindow failed: " + error);
    success &= check(
        query(first, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE && query(second, kReadAffinity) == WDA_NONE,
        "Window operation modified another window"
    );
    success &= check(WindowHider::UnhideWindow(first, normal, &error), "UnhideWindow failed: " + error);
    success &= check(query(first, kReadAffinity) == WDA_NONE, "Window affinity was not restored");

    success &= check(query(first, kSetMonitorAffinity) == 1, "Could not set original monitor affinity");
    success &= check(WindowHider::HideWindow(first, withTaskbar, &error), "Hide with taskbar option failed: " + error);
    success &= check(WindowHider::HideWindow(first, withTaskbar, &error), "Repeated hide failed: " + error);
    success &= check(query(first, kReadToolWindow) == 1, "Taskbar style was not applied");
    success &=
        check(WindowHider::UnhideWindow(first, normal, &error), "Unhide with changed preference failed: " + error);
    success &= check(
        query(first, kReadAffinity) == WDA_MONITOR && query(first, kReadToolWindow) == 0,
        "Original affinity or taskbar style was not restored"
    );

    HANDLE pinnedProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (check(pinnedProcess != nullptr, "Could not pin the test process")) {
        success &= check(
            WindowHider::HideProcessWindows(pid, withTaskbar, &error, pinnedProcess),
            "Process hide failed with a pinned identity: " + error
        );
        CloseHandle(pinnedProcess);
    } else {
        success = false;
    }
    success &= check(
        query(first, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE && query(second, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE,
        "Process hide missed a window"
    );
    success &= check(WindowHider::UnhideProcessWindows(pid, normal, &error), "Process unhide failed: " + error);
    success &= check(
        query(first, kReadAffinity) == WDA_MONITOR && query(second, kReadAffinity) == WDA_NONE &&
            query(first, kReadToolWindow) == 0 && query(second, kReadToolWindow) == 0,
        "Process unhide failed to restore window state"
    );

    const QString mutexName = QString("Local\\Evanesco.Operation.%1").arg(pid);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, reinterpret_cast<LPCWSTR>(mutexName.utf16()));
    if (check(
            mutex && WaitForSingleObject(mutex, 5000) == WAIT_OBJECT_0, "Could not hold the target's operation mutex"
        )) {
        SetEnvironmentVariableW(L"TMP", reinterpret_cast<LPCWSTR>(testDir.path().utf16()));
        SetEnvironmentVariableW(L"TEMP", reinterpret_cast<LPCWSTR>(testDir.path().utf16()));
        QString timeoutError;
        bool completed = WindowHider::HideWindow(first, randomized, &timeoutError);
        success &= check(
            !completed && timeoutError.contains("may still complete"), "Contended request did not return a safe timeout"
        );
        success &= check(
            !QDir(testDir.path()).entryList({"Evanesco-*.dll"}, QDir::Files).isEmpty(),
            "Randomized payload copy was not staged while the target was blocked"
        );
        success &=
            check(query(first, kReadAffinity) == WDA_MONITOR, "Window changed while its operation mutex was held");
        ReleaseMutex(mutex);
        bool eventuallyHidden = false;
        for (int i = 0; i < 500 && !eventuallyHidden; ++i) {
            eventuallyHidden = query(first, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE;
            if (!eventuallyHidden) {
                QThread::msleep(10);
            }
        }
        success &= check(
            eventuallyHidden && target.state() == QProcess::Running,
            "Timed-out request did not finish safely after the target was released"
        );
        success &= check(
            WindowHider::UnhideWindow(first, normal, &error),
            "Could not restore affinity after timed-out request: " + error
        );
        success &= check(query(first, kReadAffinity) == WDA_MONITOR, "Timed-out request lost the original affinity");
        bool copyRemoved = false;
        for (int i = 0; i < 500 && !copyRemoved; ++i) {
            copyRemoved = QDir(testDir.path()).entryList({"Evanesco-*.dll"}, QDir::Files).isEmpty();
            if (!copyRemoved) {
                QThread::msleep(10);
            }
        }
        success &= check(copyRemoved, "Timed-out randomized payload copy was not removed");
    } else {
        success = false;
    }
    if (mutex) {
        CloseHandle(mutex);
    }

    success &= check(query(second, kSetOriginalToolWindow) == 1, "Could not establish an original tool-window style");
    success &=
        check(WindowHider::HideWindow(second, withTaskbar, &error), "Hide of existing tool window failed: " + error);
    success &= check(
        WindowHider::UnhideWindow(second, withTaskbar, &error), "Unhide of existing tool window failed: " + error
    );
    success &= check(query(second, kReadToolWindow) == 1, "Unhide cleared an existing tool-window style");

    const QString appDir = QCoreApplication::applicationDirPath();
    const QString unicodeDir = QDir(testDir.path()).filePath(QString::fromUtf8("répertoire-测试"));
    QDir().mkpath(unicodeDir);
    const QString unicodeExecutable = QDir(unicodeDir).filePath("Evanesco.exe");
    success &= check(
        QFile::copy(QDir(appDir).filePath("Evanesco.exe"), unicodeExecutable), "Could not copy CLI to Unicode path"
    );
    success &= check(
        QFile::copy(QDir(appDir).filePath("Invisibilis32.dll"), QDir(unicodeDir).filePath("Invisibilis32.dll")) &&
            QFile::copy(QDir(appDir).filePath("Invisibilis64.dll"), QDir(unicodeDir).filePath("Invisibilis64.dll")),
        "Could not copy payloads to Unicode path"
    );
    QFile config(QDir(unicodeDir).filePath("Evanesco.ini"));
    success &= check(config.open(QIODevice::WriteOnly), "Could not isolate CLI settings");
    config.write("[payload]\nrandomizeDllFileName=true\nhideTargetTaskbarIcons=false\n");
    config.close();
    SetEnvironmentVariableW(L"TMP", reinterpret_cast<LPCWSTR>(unicodeDir.utf16()));
    SetEnvironmentVariableW(L"TEMP", reinterpret_cast<LPCWSTR>(unicodeDir.utf16()));
    const QString windowArg = QString::number(reinterpret_cast<quintptr>(second), 16);
    success &= runCommand(unicodeExecutable, {"hide", "--window", windowArg}, true);
    success &= check(
        query(second, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE, "CLI did not hide a window from a Unicode directory"
    );
    success &= runCommand(unicodeExecutable, {"unhide", "--window", windowArg}, true);
    success &= check(
        query(second, kReadAffinity) == WDA_NONE && query(second, kReadToolWindow) == 1 &&
            query(first, kReadToolWindow) == 0,
        "CLI changed another window or its original taskbar style"
    );
    success &= runCommand(unicodeExecutable, {"hide", "--window", windowArg}, true, true);
    success &= check(query(second, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE, "CLI required a GUI platform plugin");
    success &= runCommand(unicodeExecutable, {"unhide", "--window", windowArg}, true, true);
    success &= check(
        QDir(unicodeDir).entryList({"Evanesco-*.dll"}, QDir::Files).isEmpty(),
        "Randomized payload copies were not removed"
    );
    QProcess firstRequest;
    QProcess secondRequest;
    auto childEnvironment = QProcessEnvironment::systemEnvironment();
    childEnvironment.insert("QT_QPA_PLATFORM_PLUGIN_PATH", QLibraryInfo::path(QLibraryInfo::PluginsPath));
    firstRequest.setProcessEnvironment(childEnvironment);
    secondRequest.setProcessEnvironment(childEnvironment);
    firstRequest.start(unicodeExecutable, {"hide", "--window", QString::number(reinterpret_cast<quintptr>(first), 16)});
    secondRequest.start(unicodeExecutable, {"hide", "--window", windowArg});
    const bool finished = firstRequest.waitForFinished(15000) && secondRequest.waitForFinished(15000);
    success &= check(
        finished && firstRequest.exitCode() == 0 && secondRequest.exitCode() == 0,
        "Concurrent requests to one process failed"
    );
    if (!finished) {
        firstRequest.kill();
        secondRequest.kill();
        firstRequest.waitForFinished();
        secondRequest.waitForFinished();
    }
    success &= check(
        query(first, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE && query(second, kReadAffinity) == WDA_EXCLUDEFROMCAPTURE,
        "Concurrent requests overwrote each other's targets"
    );
    success &= check(
        WindowHider::UnhideProcessWindows(pid, normal, &error), "Unhide after concurrent requests failed: " + error
    );

    success &= runCommand(unicodeExecutable, {"hide", "--process", "0"}, false);

    QProcess noWindows;
    noWindows.setWorkingDirectory(testDir.path());
    noWindows.start(QString::fromLocal8Bit(argv[1]), {"--no-windows"});
    if (check(
            noWindows.waitForStarted(5000) && noWindows.waitForReadyRead(5000), "Could not start windowless process"
        )) {
        bool ok = false;
        DWORD quietPid = QString::fromUtf8(noWindows.readLine()).trimmed().toULong(&ok);
        success &= check(ok && quietPid, "Windowless process returned an invalid PID");
        QString noWindowError;
        success &= check(
            !WindowHider::HideProcessWindows(quietPid, normal, &noWindowError) && !noWindowError.isEmpty(),
            "Windowless process was reported as hidden"
        );
        success &= check(noWindows.state() == QProcess::Running, "Payload crashed a windowless process");
        noWindows.kill();
        noWindows.waitForFinished(5000);
    } else {
        success = false;
    }

    PostMessageW(first, WM_CLOSE, 0, 0);
    if (!target.waitForFinished(5000)) {
        target.kill();
        target.waitForFinished();
        success = check(false, "Target did not exit cleanly");
    }
    return success ? 0 : 1;
}
