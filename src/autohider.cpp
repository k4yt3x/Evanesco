#include "autohider.h"

#include <tlhelp32.h>
#include <windows.h>

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMetaObject>
#include <QtConcurrentRun>

#include "procutils.h"
#include "settings.h"
#include "windowhider.h"

namespace {
struct HideResult {
    bool attempted = false;
    bool succeeded = false;
    QString error;
};
}  // namespace

Autohider::Autohider(QObject* parent) : QObject(parent), m_workerThread(new WmiWorkerThread(this)), m_isRunning(false) {
    m_windowTimer.setSingleShot(true);
    m_existingTimer.setSingleShot(true);
    connect(&m_windowTimer, &QTimer::timeout, this, &Autohider::checkPendingWindows);
    connect(&m_existingTimer, &QTimer::timeout, this, &Autohider::scanExistingProcesses);
    connect(m_workerThread, &WmiWorkerThread::processCreated, this, &Autohider::onProcessCreated);
    connect(m_workerThread, &WmiWorkerThread::wmiError, this, &Autohider::onWmiError);
    connect(m_workerThread, &WmiWorkerThread::watcherFinished, this, &Autohider::onWorkerFinished);
}

Autohider::~Autohider() {
    stop();
    // COM teardown may block: the worker outlives this receiver until its thread actually exits.
    if (m_workerThread->runGeneration() && !m_workerThread->wait(0)) {
        m_workerThread->setParent(nullptr);
        m_workerThread->deleteWhenFinished();
    }
}

void Autohider::start() {
    if (m_isRunning || m_restartRequested) {
        return;
    }
    if (m_workerThread->runGeneration() && !m_workerThread->wait(0)) {
        m_restartRequested = true;
        m_workerThread->stopWatching();
        return;
    }

    QString error;
    setRunning(true);
    if (!m_workerThread->startWatching(&error)) {
        setRunning(false);
        emit errorOccurred(QString("WMI Error: %1").arg(error));
    }
}

void Autohider::stop() {
    m_restartRequested = false;
    setRunning(false);
    m_pendingProcesses.clear();
    for (const auto& canceled : m_queuedHides) {
        canceled->canceled = true;
    }
    m_queuedHides.clear();
    m_windowTimer.stop();
    closeExistingSnapshot();
    m_workerThread->stopWatching();
}

bool Autohider::isRunning() const {
    QMutexLocker locker(&m_mutex);
    return m_isRunning;
}

void Autohider::setRunning(bool running) {
    QMutexLocker locker(&m_mutex);
    m_isRunning = running;
}

void Autohider::setList(const QStringList& list) {
    {
        QMutexLocker locker(&m_mutex);
        m_list = list;
    }
    for (auto it = m_pendingProcesses.begin(); it != m_pendingProcesses.end();) {
        if (!shouldProcessBeHiddenFromList(it->path, list)) {
            it = m_pendingProcesses.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_queuedHides.begin(); it != m_queuedHides.end();) {
        if (!shouldProcessBeHiddenFromList(it.value()->path, list)) {
            it.value()->canceled = true;
            it = m_queuedHides.erase(it);
        } else {
            ++it;
        }
    }
}

QStringList Autohider::getList() const {
    QMutexLocker locker(&m_mutex);
    return m_list;
}

void Autohider::onProcessCreated(
    quint64 generation,
    DWORD processId,
    const QString& processName,
    const QString& executablePath
) {
    if (!m_isRunning || generation != m_workerThread->generation()) {
        return;
    }

    qDebug() << "Process created:" << processName;
    emit processDetected(processId, processName, executablePath);
    if (!m_isRunning || generation != m_workerThread->generation() || !shouldProcessBeHidden(executablePath)) {
        return;
    }
    queueWindowCheck(processId, processName, executablePath, false);
}

void Autohider::onWmiError(quint64 generation, const QString& errorMessage) {
    if (!m_isRunning || generation != m_workerThread->generation()) {
        return;
    }
    stop();
    emit errorOccurred(QString("WMI Error: %1").arg(errorMessage));
}

void Autohider::onWorkerFinished(quint64 generation) {
    if (generation != m_workerThread->runGeneration() || (!m_restartRequested && !m_isRunning)) {
        return;
    }
    if (!m_workerThread->wait(0)) {
        // finished can precede native TLS cleanup; zero-time polling never blocks the GUI thread.
        QTimer::singleShot(25, this, [this, generation]() { onWorkerFinished(generation); });
        return;
    }
    if (m_restartRequested) {
        m_restartRequested = false;
        start();
    } else if (generation == m_workerThread->generation()) {
        setRunning(false);
        m_pendingProcesses.clear();
        m_windowTimer.stop();
        closeExistingSnapshot();
        emit errorOccurred("WMI watcher stopped unexpectedly. Re-enable autohide to retry.");
    }
}

bool Autohider::shouldProcessBeHidden(const QString& executablePath) const {
    return shouldProcessBeHiddenFromList(executablePath, getList());
}

bool Autohider::shouldProcessBeHiddenFromList(const QString& executablePath, const QStringList& list) const {
    return isProcessNameInListFromList(getProcessName(executablePath), list) ||
           isFullPathInListFromList(executablePath, list);
}

bool Autohider::isProcessNameInListFromList(const QString& processName, const QStringList& list) const {
    for (const QString& listEntry : list) {
        if (!listEntry.contains('\\') && !listEntry.contains('/') &&
            processName.compare(listEntry, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

bool Autohider::isFullPathInListFromList(const QString& fullPath, const QStringList& list) const {
    const QString normalizedFullPath = normalizePath(fullPath);
    for (const QString& listEntry : list) {
        if (!listEntry.contains('\\') && !listEntry.contains('/')) {
            continue;
        }
        const QString normalizedListEntry = normalizePath(listEntry);
        if (normalizedFullPath == normalizedListEntry) {
            return true;
        }
        // Only a relative entry may match a suffix, and it must begin at a path-component boundary.
        if (QDir::isRelativePath(listEntry) && normalizedFullPath.endsWith('/' + normalizedListEntry)) {
            return true;
        }
    }
    return false;
}

bool Autohider::processHasWindows(DWORD processId) const {
    return ProcUtils::processHasVisibleTopLevelWindow(processId);
}

QString Autohider::getProcessName(const QString& executablePath) const {
    return QFileInfo(executablePath).fileName();
}

QString Autohider::normalizePath(const QString& path) const {
    if (path.isEmpty()) {
        return path;
    }
    QString normalized = QDir::cleanPath(QString(path).replace('\\', '/')).toLower();
    if (normalized.length() > 1 && normalized.endsWith('/')) {
        normalized.chop(1);
    }
    return normalized;
}

void Autohider::queueWindowCheck(DWORD processId, const QString& processName, const QString& path, bool existing) {
    if (!m_isRunning || !shouldProcessBeHidden(path) || m_pendingProcesses.contains(processId) ||
        m_queuedHides.contains(processId)) {
        return;
    }
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, processId);
    if (!handle) {
        DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) {
            emit errorOccurred(QString("Cannot watch %1 (PID %2): run Evanesco with the target's privileges")
                                   .arg(processName)
                                   .arg(processId));
        } else if (error != ERROR_INVALID_PARAMETER) {
            emit errorOccurred(
                QString("Cannot watch %1 (PID %2): Windows error %3").arg(processName).arg(processId).arg(error)
            );
        }
        return;
    }
    auto identity = std::make_shared<ProcessIdentity>(handle);
    if (WaitForSingleObject(handle, 0) != WAIT_TIMEOUT) {
        return;
    }
    wchar_t imagePath[32768];
    DWORD length = 32768;
    if (!QueryFullProcessImageNameW(handle, 0, imagePath, &length)) {
        DWORD error = GetLastError();
        if (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT) {
            emit errorOccurred(QString("Cannot read the executable path for %1 (PID %2): Windows error %3")
                                   .arg(processName)
                                   .arg(processId)
                                   .arg(error));
        }
        return;
    }
    const QString actualPath = QString::fromWCharArray(imagePath, length);
    const bool cachedPathIsName = !path.contains('\\') && !path.contains('/');
    const bool sameImage = cachedPathIsName ? getProcessName(actualPath).compare(path, Qt::CaseInsensitive) == 0
                                            : normalizePath(actualPath) == normalizePath(path);
    if (!sameImage || !shouldProcessBeHidden(actualPath)) {
        return;
    }
    PendingProcess process{
        getProcessName(actualPath),
        actualPath,
        QDeadlineTimer(qMax(0, Settings::instance()->maxWindowCreationWaitMs())),
        existing,
        identity
    };
    if (processHasWindows(processId)) {
        hideMatchingProcess(processId, process);
    } else if (!process.deadline.hasExpired()) {
        m_pendingProcesses.insert(processId, process);
        if (!m_windowTimer.isActive()) {
            m_windowTimer.start(kWindowCheckIntervalMs);
        }
    } else {
        qDebug() << "Process has no windows, skipping hiding:" << processName;
    }
}

void Autohider::checkPendingWindows() {
    if (!m_isRunning) {
        return;
    }
    const auto ids = m_pendingProcesses.keys();
    for (DWORD processId : ids) {
        if (!m_isRunning) {
            return;
        }
        auto it = m_pendingProcesses.find(processId);
        if (it == m_pendingProcesses.end()) {
            continue;
        }
        if (WaitForSingleObject(it->identity->handle, 0) != WAIT_TIMEOUT || !shouldProcessBeHidden(it->path)) {
            m_pendingProcesses.erase(it);
        } else if (processHasWindows(processId)) {
            PendingProcess process = it.value();
            m_pendingProcesses.erase(it);
            hideMatchingProcess(processId, process);
        } else if (it->deadline.hasExpired()) {
            m_pendingProcesses.erase(it);
        }
    }
    if (m_isRunning && !m_pendingProcesses.isEmpty()) {
        m_windowTimer.start(kWindowCheckIntervalMs);
    }
}

void Autohider::hideMatchingProcess(DWORD processId, const PendingProcess& process) {
    if (!m_isRunning || !shouldProcessBeHidden(process.path) || m_queuedHides.contains(processId) ||
        WaitForSingleObject(process.identity->handle, 0) != WAIT_TIMEOUT) {
        return;
    }
    WindowHider::Options options;
    options.hideTaskbarIcon = false;
    options.randomizeDllFileName = Settings::instance()->randomizeDllFileName();
    const auto job = std::make_shared<HideJob>();
    job->path = process.path;
    m_queuedHides.insert(processId, job);
    auto* watcher = new QFutureWatcher<HideResult>(this);
    connect(watcher, &QFutureWatcher<HideResult>::finished, this, [this, watcher, job, processId, process]() {
        const HideResult result = watcher->result();
        watcher->deleteLater();
        if (m_queuedHides.value(processId) == job) {
            m_queuedHides.remove(processId);
        }
        if (!result.attempted) {
            return;
        }
        if (!result.succeeded) {
            emit errorOccurred(
                QString("Failed to hide process %1 (PID: %2): %3").arg(process.name).arg(processId).arg(result.error)
            );
            return;
        }
        // An injection already in progress cannot be canceled; report what actually happened even after stop().
        if (process.existing) {
            ++m_existingHidden;
            qDebug() << "Hidden existing process:" << process.name << "(PID:" << processId << ")";
        }
        emit processHidden(processId, process.name, process.path);
        if (m_isRunning && shouldProcessBeHidden(process.path) && Settings::instance()->autohideNotify()) {
            emit notificationRequested(
                "Process Hidden",
                process.existing ? QString("Existing process '%1' has been hidden").arg(process.name)
                                 : QString("Process '%1' has been automatically hidden").arg(process.name)
            );
        }
    });
    watcher->setFuture(QtConcurrent::run([job, options, processId, identity = process.identity]() {
        HideResult result;
        if (!job->canceled.load() && WaitForSingleObject(identity->handle, 0) == WAIT_TIMEOUT) {
            result.attempted = true;
            result.succeeded = WindowHider::HideProcessWindows(processId, options, &result.error, identity->handle);
        }
        return result;
    }));
}

void Autohider::hideExistingProcesses() {
    if (!m_isRunning) {
        return;
    }
    closeExistingSnapshot();
    if (getList().isEmpty()) {
        qDebug() << "No processes in autohide list, skipping existing process hiding";
        return;
    }
    m_existingChecked = 0;
    m_existingHidden = 0;
    m_existingSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (m_existingSnapshot == INVALID_HANDLE_VALUE) {
        emit errorOccurred(QString("Failed to create process snapshot (error %1)").arg(GetLastError()));
        return;
    }
    m_existingEntry.dwSize = sizeof(m_existingEntry);
    if (!Process32First(m_existingSnapshot, &m_existingEntry)) {
        DWORD error = GetLastError();
        closeExistingSnapshot();
        if (error != ERROR_NO_MORE_FILES) {
            emit errorOccurred(QString("Failed to read process snapshot (error %1)").arg(error));
        }
        return;
    }
    m_existingTimer.start(0);
}

void Autohider::scanExistingProcesses() {
    for (int n = 0; m_isRunning && m_existingSnapshot != INVALID_HANDLE_VALUE && n < kExistingScanBatchSize; ++n) {
        const DWORD processId = m_existingEntry.th32ProcessID;
        if (processId > 4) {
            ++m_existingChecked;
            QString path = ProcUtils::getProcessExecutablePath(processId);
            if (m_isRunning && !path.isEmpty() && shouldProcessBeHidden(path)) {
                queueWindowCheck(processId, getProcessName(path), path, true);
            }
        }
        if (!m_isRunning || m_existingSnapshot == INVALID_HANDLE_VALUE) {
            return;
        }
        if (!Process32Next(m_existingSnapshot, &m_existingEntry)) {
            DWORD error = GetLastError();
            closeExistingSnapshot();
            if (error != ERROR_NO_MORE_FILES) {
                emit errorOccurred(QString("Failed to read process snapshot (error %1)").arg(error));
            }
            qDebug() << "Finished checking existing processes. Checked:" << m_existingChecked
                     << "Hidden so far:" << m_existingHidden;
            return;
        }
    }
    if (m_isRunning && m_existingSnapshot != INVALID_HANDLE_VALUE) {
        m_existingTimer.start(0);
    }
}

void Autohider::closeExistingSnapshot() {
    m_existingTimer.stop();
    if (m_existingSnapshot != INVALID_HANDLE_VALUE) {
        if (!CloseHandle(m_existingSnapshot)) {
            qWarning() << "Failed to close process snapshot:" << GetLastError();
        }
        m_existingSnapshot = INVALID_HANDLE_VALUE;
    }
}

// WmiWorkerThread Implementation
WmiWorkerThread::WmiWorkerThread(QObject* parent)
    : QThread(parent),
      m_pSvc(nullptr),
      m_pLoc(nullptr),
      m_pUnsecApp(nullptr),
      m_pStubUnk(nullptr),
      m_pStubSink(nullptr),
      m_pSink(nullptr),
      m_shouldStop(false),
      m_stopEvent(nullptr) {}

WmiWorkerThread::~WmiWorkerThread() {
    stopWatching();
    if (m_stopEvent && !CloseHandle(m_stopEvent)) {
        qWarning() << "Failed to close WMI stop event:" << GetLastError();
    }
}

bool WmiWorkerThread::startWatching(QString* errorMessage) {
    if (isRunning()) {
        *errorMessage = "WMI worker is still stopping";
        return false;
    }
    if (!m_stopEvent) {
        m_stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
        if (!m_stopEvent) {
            *errorMessage = QString("Failed to create stop event, error: %1").arg(GetLastError());
            return false;
        }
    }
    if (!ResetEvent(m_stopEvent)) {
        *errorMessage = QString("Failed to reset stop event, error: %1").arg(GetLastError());
        return false;
    }
    m_shouldStop = false;
    m_runGeneration = ++m_generation;
    start();
    return true;
}

void WmiWorkerThread::stopWatching() {
    m_shouldStop = true;
    ++m_generation;
    if (m_stopEvent && !SetEvent(m_stopEvent)) {
        qWarning() << "Failed to signal WMI stop event:" << GetLastError();
    }
}

void WmiWorkerThread::deleteWhenFinished() {
    if (!wait(0)) {
        QTimer::singleShot(25, this, &WmiWorkerThread::deleteWhenFinished);
    } else {
        deleteLater();
    }
}

void WmiWorkerThread::run() {
    const quint64 generation = m_runGeneration;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        emit wmiError(
            generation, QString("Failed to initialize COM: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
    } else {
        hr = CoInitializeSecurity(
            nullptr,
            -1,
            nullptr,
            nullptr,
            RPC_C_AUTHN_LEVEL_NONE,
            RPC_C_IMP_LEVEL_IMPERSONATE,
            nullptr,
            EOAC_NONE,
            nullptr
        );
        if (FAILED(hr) && hr != RPC_E_TOO_LATE) {
            emit wmiError(
                generation,
                QString("Failed to initialize COM security: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
            );
        } else {
            if (!m_shouldStop && initializeWmi(generation) && !m_shouldStop) {
                emit watcherReady(generation);
                processWmiEvents(generation);
            }
            cleanupWmi(generation);
        }
        CoUninitialize();
    }
    emit watcherFinished(generation);
}

bool WmiWorkerThread::initializeWmi(quint64 generation) {
    HRESULT hr = CoCreateInstance(
        CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, reinterpret_cast<LPVOID*>(&m_pLoc)
    );
    if (FAILED(hr)) {
        emit wmiError(
            generation, QString("Failed to create WbemLocator: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
        return false;
    }
    if (m_shouldStop) {
        return false;
    }
    hr = m_pLoc->ConnectServer(_bstr_t(L"ROOT\\CIMV2"), nullptr, nullptr, nullptr, 0, nullptr, nullptr, &m_pSvc);
    if (FAILED(hr)) {
        emit wmiError(
            generation, QString("Failed to connect to WMI: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
        return false;
    }
    if (m_shouldStop) {
        return false;
    }
    hr = CoSetProxyBlanket(
        m_pSvc,
        RPC_C_AUTHN_WINNT,
        RPC_C_AUTHZ_NONE,
        nullptr,
        RPC_C_AUTHN_LEVEL_CALL,
        RPC_C_IMP_LEVEL_IMPERSONATE,
        nullptr,
        EOAC_NONE
    );
    if (FAILED(hr)) {
        emit wmiError(
            generation, QString("Failed to set proxy blanket: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
        return false;
    }
    return !m_shouldStop && setupEventSink(generation);
}

bool WmiWorkerThread::setupEventSink(quint64 generation) {
    HRESULT hr = CoCreateInstance(
        CLSID_UnsecuredApartment,
        nullptr,
        CLSCTX_LOCAL_SERVER,
        IID_IUnsecuredApartment,
        reinterpret_cast<void**>(&m_pUnsecApp)
    );
    if (FAILED(hr)) {
        emit wmiError(
            generation,
            QString("Failed to create unsecured apartment: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
        return false;
    }
    if (m_shouldStop) {
        return false;
    }
    m_pSink = new WmiEventSink(this, generation);
    hr = m_pUnsecApp->CreateObjectStub(m_pSink, &m_pStubUnk);
    if (FAILED(hr)) {
        emit wmiError(
            generation, QString("Failed to create object stub: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
        return false;
    }
    if (m_shouldStop) {
        return false;
    }
    hr = m_pStubUnk->QueryInterface(IID_IWbemObjectSink, reinterpret_cast<void**>(&m_pStubSink));
    if (FAILED(hr)) {
        emit wmiError(
            generation, QString("Failed to query WMI sink stub: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
        return false;
    }
    if (m_shouldStop) {
        return false;
    }
    hr = m_pSvc->ExecNotificationQueryAsync(
        _bstr_t(L"WQL"),
        _bstr_t(L"SELECT * FROM __InstanceCreationEvent WITHIN 1 WHERE TargetInstance ISA 'Win32_Process'"),
        WBEM_FLAG_SEND_STATUS,
        nullptr,
        m_pStubSink
    );
    if (FAILED(hr)) {
        emit wmiError(
            generation,
            QString("Failed to register for process events: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'))
        );
        return false;
    }
    m_subscriptionActive = true;
    return true;
}

void WmiWorkerThread::processWmiEvents(quint64 generation) {
    qDebug() << "WMI event loop started";
    while (!m_shouldStop) {
        DWORD waitResult = MsgWaitForMultipleObjects(1, &m_stopEvent, FALSE, INFINITE, QS_ALLINPUT);
        if (waitResult == WAIT_OBJECT_0) {
            break;
        }
        if (waitResult == WAIT_OBJECT_0 + 1) {
            MSG msg;
            while (!m_shouldStop && PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
        } else {
            emit wmiError(
                generation,
                QString("WMI event loop wait failed (result %1, error %2)")
                    .arg(waitResult)
                    .arg(waitResult == WAIT_FAILED ? GetLastError() : 0)
            );
            break;
        }
    }
    qDebug() << "WMI event loop stopped";
}

void WmiWorkerThread::cleanupWmi(quint64 generation) {
    if (m_subscriptionActive) {
        HRESULT hr = m_pSvc->CancelAsyncCall(m_pStubSink);
        if (FAILED(hr)) {
            const QString error =
                QString("Failed to cancel WMI subscription: 0x%1").arg(static_cast<uint32_t>(hr), 8, 16, QChar('0'));
            qWarning() << error;
            if (!m_shouldStop) {
                emit wmiError(generation, error);
            }
        }
        m_subscriptionActive = false;
    }
    if (m_pSink) {
        m_pSink->detachParent();
    }
    if (m_pStubSink) {
        m_pStubSink->Release();
        m_pStubSink = nullptr;
    }
    if (m_pStubUnk) {
        m_pStubUnk->Release();
        m_pStubUnk = nullptr;
    }
    if (m_pUnsecApp) {
        m_pUnsecApp->Release();
        m_pUnsecApp = nullptr;
    }
    if (m_pSvc) {
        m_pSvc->Release();
        m_pSvc = nullptr;
    }
    if (m_pSink) {
        m_pSink->Release();
        m_pSink = nullptr;
    }
    if (m_pLoc) {
        m_pLoc->Release();
        m_pLoc = nullptr;
    }
}

// WmiEventSink Implementation
WmiEventSink::WmiEventSink(WmiWorkerThread* parent, quint64 generation)
    : m_refCount(1), m_parent(parent), m_generation(generation) {}

WmiEventSink::~WmiEventSink() {}

void WmiEventSink::detachParent() {
    QMutexLocker locker(&m_parentMutex);
    m_parent = nullptr;
}

HRESULT WmiEventSink::QueryInterface(REFIID riid, void** ppv) {
    if (riid == IID_IUnknown || riid == IID_IWbemObjectSink) {
        *ppv = static_cast<IWbemObjectSink*>(this);
        AddRef();
        return WBEM_S_NO_ERROR;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG WmiEventSink::AddRef() {
    return InterlockedIncrement(&m_refCount);
}

ULONG WmiEventSink::Release() {
    LONG refCount = InterlockedDecrement(&m_refCount);
    if (refCount == 0) {
        delete this;
    }
    return refCount;
}

HRESULT WmiEventSink::Indicate(LONG lObjectCount, IWbemClassObject** apObjArray) {
    for (LONG i = 0; i < lObjectCount; i++) {
        DWORD processId;
        QString processName;
        QString executablePath;

        if (extractProcessInfo(apObjArray[i], &processId, &processName, &executablePath)) {
            QMutexLocker locker(&m_parentMutex);
            if (m_parent) {
                QMetaObject::invokeMethod(
                    m_parent,
                    [parent = m_parent, generation = m_generation, processId, processName, executablePath]() {
                        parent->processCreated(generation, processId, processName, executablePath);
                    },
                    Qt::QueuedConnection
                );
            }
        }
    }

    return WBEM_S_NO_ERROR;
}

HRESULT WmiEventSink::SetStatus(LONG lFlags, HRESULT hResult, BSTR strParam, IWbemClassObject* pObjParam) {
    if ((FAILED(hResult) || lFlags == WBEM_STATUS_COMPLETE) && hResult != WBEM_E_CALL_CANCELLED) {
        QString errorMsg =
            FAILED(hResult)
                ? QString("WMI SetStatus error: 0x%1").arg(static_cast<uint32_t>(hResult), 8, 16, QChar('0'))
                : QString("WMI process event subscription ended unexpectedly");
        QMutexLocker locker(&m_parentMutex);
        if (m_parent) {
            QMetaObject::invokeMethod(
                m_parent,
                [parent = m_parent, generation = m_generation, errorMsg]() { parent->wmiError(generation, errorMsg); },
                Qt::QueuedConnection
            );
        }
    }

    return WBEM_S_NO_ERROR;
}

bool WmiEventSink::extractProcessInfo(
    IWbemClassObject* pObj,
    DWORD* processId,
    QString* processName,
    QString* executablePath
) {
    if (!pObj || !processId || !processName || !executablePath) {
        return false;
    }

    VARIANT vtInstance;
    VariantInit(&vtInstance);
    HRESULT hr = pObj->Get(L"TargetInstance", 0, &vtInstance, nullptr, nullptr);
    if (FAILED(hr) || vtInstance.vt != VT_UNKNOWN || !vtInstance.punkVal) {
        VariantClear(&vtInstance);
        return false;
    }

    IWbemClassObject* pTargetInstance = nullptr;
    hr = vtInstance.punkVal->QueryInterface(IID_IWbemClassObject, reinterpret_cast<void**>(&pTargetInstance));
    VariantClear(&vtInstance);
    if (FAILED(hr)) {
        return false;
    }

    VARIANT vtProcessId;
    VariantInit(&vtProcessId);
    hr = pTargetInstance->Get(L"ProcessId", 0, &vtProcessId, nullptr, nullptr);
    bool validProcessId = SUCCEEDED(hr) && (vtProcessId.vt == VT_I4 || vtProcessId.vt == VT_UI4);
    if (validProcessId) {
        *processId = vtProcessId.ulVal;
    }
    VariantClear(&vtProcessId);
    if (!validProcessId) {
        pTargetInstance->Release();
        return false;
    }

    VARIANT vtName;
    VariantInit(&vtName);
    hr = pTargetInstance->Get(L"Name", 0, &vtName, nullptr, nullptr);
    *processName = SUCCEEDED(hr) && vtName.vt == VT_BSTR ? bstrToQString(vtName.bstrVal) : QString("Unknown");
    VariantClear(&vtName);
    pTargetInstance->Release();

    // Get executable path using ProcUtils (more reliable than WMI for path)
    *executablePath = ProcUtils::getProcessExecutablePath(*processId);
    if (executablePath->isEmpty()) {
        // Fallback: use process name as path
        *executablePath = *processName;
    }

    return true;
}

QString WmiEventSink::bstrToQString(BSTR bstr) {
    if (!bstr) {
        return QString();
    }
    return QString::fromWCharArray(bstr, SysStringLen(bstr));
}
