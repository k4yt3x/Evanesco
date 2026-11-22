#include <windows.h>

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QProcess>
#include <QSemaphore>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrentRun>

#include <memory>

#include "autohider.h"
#include "procutils.h"
#include "windowhider.h"

namespace {
int affinity(HWND window) {
    DWORD_PTR result = 0;
    if (!SendMessageTimeoutW(window, WM_APP + 1, 0, 0, SMTO_ABORTIFHUNG, 3000, &result)) {
        return -1;
    }
    return static_cast<int>(result);
}

bool check(bool condition, const QString& message) {
    if (!condition) {
        QTextStream(stderr) << message << Qt::endl;
    }
    return condition;
}
}  // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    app.setOrganizationName("Evanesco-Test");
    if (argc != 2) {
        return 1;
    }
    if (QFileInfo::exists(QDir(QCoreApplication::applicationDirPath()).filePath("Evanesco.ini"))) {
        check(false, "Refusing autohide test: a portable Evanesco.ini exists beside the test executable");
        return 1;
    }
    QTemporaryDir directory(QDir::current().filePath("autohide-XXXXXX"));
    if (!directory.isValid()) {
        return 1;
    }
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const QString copiedPath = QDir(directory.path()).filePath("NotApps/window_target64.exe");
    if (!QDir().mkpath(QFileInfo(copiedPath).absolutePath()) ||
        !QFile::copy(QString::fromLocal8Bit(argv[1]), copiedPath)) {
        return check(false, "Could not prepare autohide test target") ? 0 : 1;
    }

    Autohider watcher;
    watcher.setList({"Apps\\window_target64.exe"});
    WmiWorkerThread* worker = watcher.findChild<WmiWorkerThread*>();
    if (!check(worker != nullptr, "WMI worker is missing")) {
        return 1;
    }
    bool ready = false;
    bool detected = false;
    bool hidden = false;
    DWORD targetPid = 0;
    QString workerError;
    QEventLoop loop;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(worker, &WmiWorkerThread::watcherReady, &loop, [&](quint64 generation) {
        if (generation == worker->generation()) {
            ready = true;
            loop.quit();
        }
    });
    QObject::connect(&watcher, &Autohider::errorOccurred, &loop, [&](const QString& error) {
        workerError = error;
        loop.quit();
    });
    QObject::connect(&watcher, &Autohider::processDetected, &loop, [&](DWORD pid) {
        if (pid == targetPid) {
            detected = true;
            loop.quit();
        }
    });
    QObject::connect(&watcher, &Autohider::processHidden, &loop, [&](DWORD pid) {
        if (pid == targetPid) {
            hidden = true;
            loop.quit();
        }
    });

    watcher.start();
    watchdog.start(15000);
    if (!ready && workerError.isEmpty()) {
        loop.exec();
    }
    watchdog.stop();
    if (workerError.contains("Failed to connect to WMI: 0x80070005")) {
        QTextStream(stderr) << "WMI access denied in this session; autohide integration skipped" << Qt::endl;
        watcher.stop();
        return 77;
    }
    if (!check(workerError.isEmpty() && ready, "WMI watcher could not start: " + workerError)) {
        watcher.stop();
        return 1;
    }

    QProcess target;
    target.setWorkingDirectory(directory.path());
    target.start(copiedPath);
    if (!check(target.waitForStarted(5000) && target.waitForReadyRead(5000), "Could not start autohide target")) {
        watcher.stop();
        return 1;
    }
    QStringList info = QString::fromUtf8(target.readLine()).simplified().split(' ');
    bool pidOk = false;
    bool handleOk = false;
    bool secondHandleOk = false;
    targetPid = info.value(0).toULong(&pidOk);
    HWND first = reinterpret_cast<HWND>(info.value(1).toULongLong(&handleOk, 16));
    HWND second = reinterpret_cast<HWND>(info.value(2).toULongLong(&secondHandleOk, 16));
    if (!check(
            pidOk && handleOk && secondHandleOk && targetPid && first && second, "Autohide target identity is invalid"
        )) {
        target.kill();
        target.waitForFinished();
        watcher.stop();
        return 1;
    }
    watchdog.start(15000);
    if (!detected && workerError.isEmpty()) {
        loop.exec();
    }
    watchdog.stop();
    bool success = check(workerError.isEmpty() && detected, "WMI did not detect the test process: " + workerError);
    success &= check(affinity(first) == WDA_NONE, "Relative-path suffix hid an unrelated executable");

    const QString stalePath = QDir(directory.path()).filePath("OtherApps/window_target64.exe");
    watcher.setList({stalePath});
    emit worker->processCreated(worker->generation(), targetPid, "window_target64.exe", stalePath);
    success &= check(QThreadPool::globalInstance()->waitForDone(10000), "Stale-event hide job did not finish");
    QCoreApplication::processEvents();
    success &= check(affinity(first) == WDA_NONE, "A stale process event hid a different executable");

    watcher.hideExistingProcesses();
    watcher.setList({copiedPath});
    watchdog.start(20000);
    if (!hidden && workerError.isEmpty()) {
        loop.exec();
    }
    watchdog.stop();
    success &= check(
        workerError.isEmpty() && hidden && affinity(first) == WDA_EXCLUDEFROMCAPTURE,
        "Existing-process scan did not hide the selected process: " + workerError
    );

    QString error;
    success &= check(
        WindowHider::UnhideProcessWindows(targetPid, WindowHider::Options{}, &error),
        "Could not unhide test target: " + error
    );
    hidden = false;
    QThreadPool* pool = QThreadPool::globalInstance();
    success &= check(pool->waitForDone(10000), "Previous hide worker did not finish");
    const int previousMaxThreads = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    const auto blockerEntered = std::make_shared<QSemaphore>();
    const auto releaseBlocker = std::make_shared<QSemaphore>();
    auto blocker = QtConcurrent::run(pool, [blockerEntered, releaseBlocker]() {
        blockerEntered->release();
        releaseBlocker->acquire();
    });
    const bool blockerStarted = blockerEntered->tryAcquire(1, 5000);
    const bool poolOccupied = blockerStarted && pool->activeThreadCount() == 1;
    success &= check(poolOccupied, "Could not exclusively occupy the hide worker pool");
    quint64 generation = worker->generation();
    if (poolOccupied) {
        // The hide job stays queued until the list change cancels it.
        emit worker->processCreated(generation, targetPid, "window_target64.exe", copiedPath);
    }
    watcher.setList({});
    releaseBlocker->release();
    const bool poolDrained = pool->waitForDone(10000);
    pool->setMaxThreadCount(previousMaxThreads);
    success &= check(poolDrained && blocker.isFinished(), "Queued autohide job did not finish");
    QCoreApplication::processEvents();
    success &= check(!hidden && affinity(first) == WDA_NONE, "A queued hide survived a list change");

    ShowWindow(first, SW_HIDE);
    ShowWindow(second, SW_HIDE);
    const bool noVisibleWindows = !ProcUtils::processHasVisibleTopLevelWindow(targetPid);
    success &= check(noVisibleWindows, "Could not put the test target into a pending-window state");
    if (noVisibleWindows) {
        watcher.setList({copiedPath});
        emit worker->processCreated(generation, targetPid, "window_target64.exe", copiedPath);
        watcher.setList({});
    }
    ShowWindow(first, SW_SHOW);
    ShowWindow(second, SW_SHOW);
    // Re-add before polling so the normal match check cannot mask an uncanceled pending entry.
    watcher.setList({copiedPath});
    if (noVisibleWindows) {
        success &= check(
            QMetaObject::invokeMethod(&watcher, "checkPendingWindows", Qt::DirectConnection),
            "Could not check the previously pending process"
        );
        success &= check(pool->waitForDone(10000), "Pending-window hide job did not finish");
        QCoreApplication::processEvents();
        success &= check(!hidden && affinity(first) == WDA_NONE, "A pending match survived a list change");
    }
    detected = false;
    hidden = false;
    QProcess fresh;
    fresh.setWorkingDirectory(directory.path());
    fresh.start(copiedPath);
    if (!check(fresh.waitForStarted(5000) && fresh.waitForReadyRead(5000), "Could not start new-process target")) {
        watcher.stop();
        PostMessageW(first, WM_CLOSE, 0, 0);
        target.waitForFinished(5000);
        return 1;
    }
    info = QString::fromUtf8(fresh.readLine()).simplified().split(' ');
    targetPid = info.value(0).toULong(&pidOk);
    HWND freshWindow = reinterpret_cast<HWND>(info.value(1).toULongLong(&handleOk, 16));
    if (!check(pidOk && handleOk && targetPid && freshWindow, "New-process target identity is invalid")) {
        fresh.kill();
        fresh.waitForFinished();
        watcher.stop();
        PostMessageW(first, WM_CLOSE, 0, 0);
        target.waitForFinished(5000);
        return 1;
    }
    watchdog.start(20000);
    while ((!detected || !hidden) && workerError.isEmpty() && watchdog.isActive()) {
        loop.exec();
    }
    watchdog.stop();
    success &= check(
        workerError.isEmpty() && detected && hidden && affinity(freshWindow) == WDA_EXCLUDEFROMCAPTURE,
        "Newly created matching process was not detected and hidden: " + workerError
    );
    success &= check(affinity(first) == WDA_NONE, "A stale match hid the old test process");

    error.clear();
    success &= check(
        WindowHider::UnhideProcessWindows(targetPid, WindowHider::Options{}, &error),
        "Could not unhide new-process target: " + error
    );
    QSemaphore finishedEntered;
    QSemaphore allowFinish;
    // Hold the native thread inside finished so GUI delivery precedes native thread completion.
    const auto finishBarrier = QObject::connect(
        worker,
        &QThread::finished,
        &loop,
        [&]() {
            finishedEntered.release();
            allowFinish.acquire();
        },
        Qt::DirectConnection
    );
    generation = worker->generation();
    watcher.stop();
    QMetaObject::invokeMethod(
        worker,
        [worker, generation, targetPid, copiedPath]() {
            emit worker->processCreated(generation, targetPid, "window_target64.exe", copiedPath);
        },
        Qt::QueuedConnection
    );
    QCoreApplication::processEvents();
    success &= check(affinity(freshWindow) == WDA_NONE, "Stopped watcher hid a queued process");
    ready = false;
    watcher.start();
    const bool heldFinish = finishedEntered.tryAcquire(1, 5000);
    success &= check(heldFinish, "WMI worker did not enter the controlled finish barrier");
    if (heldFinish) {
        QCoreApplication::processEvents();
        success &= check(!ready, "WMI watcher restarted before the old thread completed");
    }
    QObject::disconnect(finishBarrier);
    allowFinish.release();
    watchdog.start(15000);
    while (!ready && workerError.isEmpty() && watchdog.isActive()) {
        loop.exec();
    }
    watchdog.stop();
    success &= check(workerError.isEmpty() && ready, "WMI watcher did not restart after a nonblocking stop");
    watcher.stop();
    PostMessageW(freshWindow, WM_CLOSE, 0, 0);
    if (!fresh.waitForFinished(5000)) {
        fresh.kill();
        fresh.waitForFinished();
        success = check(false, "New-process target did not exit");
    }
    PostMessageW(first, WM_CLOSE, 0, 0);
    if (!target.waitForFinished(5000)) {
        target.kill();
        target.waitForFinished();
        success = check(false, "Autohide target did not exit");
    }
    return success ? 0 : 1;
}
