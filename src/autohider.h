#pragma once

#include <comdef.h>
#include <tlhelp32.h>
#include <wbemidl.h>
#include <windows.h>

#include <QDeadlineTimer>
#include <QHash>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <memory>

class WmiEventSink;
class WmiWorkerThread;

class Autohider : public QObject {
    Q_OBJECT

   public:
    explicit Autohider(QObject* parent = nullptr);
    ~Autohider();

    void start();
    void stop();
    bool isRunning() const;

    void hideExistingProcesses();

    void setList(const QStringList& list);
    QStringList getList() const;

   signals:
    void processHidden(DWORD processId, const QString& processName, const QString& executablePath);
    void processDetected(DWORD processId, const QString& processName, const QString& executablePath);
    void errorOccurred(const QString& errorMessage);
    void notificationRequested(const QString& title, const QString& message);

   private slots:
    void
    onProcessCreated(quint64 generation, DWORD processId, const QString& processName, const QString& executablePath);
    void onWmiError(quint64 generation, const QString& errorMessage);
    void checkPendingWindows();
    void scanExistingProcesses();
    void onWorkerFinished(quint64 generation);

   private:
    struct ProcessIdentity {
        explicit ProcessIdentity(HANDLE value) : handle(value) {}
        ~ProcessIdentity() { CloseHandle(handle); }

        ProcessIdentity(const ProcessIdentity&) = delete;
        ProcessIdentity& operator=(const ProcessIdentity&) = delete;

        HANDLE handle;
    };

    struct PendingProcess {
        QString name;
        QString path;
        QDeadlineTimer deadline;
        bool existing;
        std::shared_ptr<ProcessIdentity> identity;
    };

    struct HideJob {
        QString path;
        std::atomic_bool canceled{false};
    };

    bool shouldProcessBeHidden(const QString& executablePath) const;
    bool shouldProcessBeHiddenFromList(const QString& executablePath, const QStringList& list) const;
    bool isProcessNameInListFromList(const QString& processName, const QStringList& list) const;
    bool isFullPathInListFromList(const QString& fullPath, const QStringList& list) const;
    bool processHasWindows(DWORD processId) const;
    QString getProcessName(const QString& executablePath) const;
    QString normalizePath(const QString& path) const;
    void queueWindowCheck(DWORD processId, const QString& processName, const QString& path, bool existing);
    void hideMatchingProcess(DWORD processId, const PendingProcess& process);
    void closeExistingSnapshot();
    void setRunning(bool running);

    WmiWorkerThread* m_workerThread;
    QStringList m_list;
    bool m_isRunning;
    bool m_restartRequested = false;
    mutable QMutex m_mutex;
    QHash<DWORD, PendingProcess> m_pendingProcesses;
    QHash<DWORD, std::shared_ptr<HideJob>> m_queuedHides;
    QTimer m_windowTimer;
    QTimer m_existingTimer;
    HANDLE m_existingSnapshot = INVALID_HANDLE_VALUE;
    PROCESSENTRY32 m_existingEntry = {};
    int m_existingChecked = 0;
    int m_existingHidden = 0;

    static constexpr int kWindowCheckIntervalMs = 100;
    static constexpr int kExistingScanBatchSize = 8;
};

class WmiWorkerThread : public QThread {
    Q_OBJECT

   public:
    explicit WmiWorkerThread(QObject* parent = nullptr);
    ~WmiWorkerThread();

    bool startWatching(QString* errorMessage);
    void stopWatching();
    void deleteWhenFinished();
    quint64 generation() const { return m_generation.load(); }
    quint64 runGeneration() const { return m_runGeneration; }

   signals:
    void processCreated(quint64 generation, DWORD processId, const QString& processName, const QString& executablePath);
    void wmiError(quint64 generation, const QString& errorMessage);
    void watcherReady(quint64 generation);
    void watcherFinished(quint64 generation);

   protected:
    void run() override;

   private:
    bool initializeWmi(quint64 generation);
    void cleanupWmi(quint64 generation);
    bool setupEventSink(quint64 generation);
    void processWmiEvents(quint64 generation);

    IWbemServices* m_pSvc;
    IWbemLocator* m_pLoc;
    IUnsecuredApartment* m_pUnsecApp;
    IUnknown* m_pStubUnk;
    IWbemObjectSink* m_pStubSink;
    WmiEventSink* m_pSink;
    bool m_subscriptionActive = false;

    std::atomic_bool m_shouldStop;
    std::atomic<quint64> m_generation{0};
    quint64 m_runGeneration = 0;
    HANDLE m_stopEvent;
};

class WmiEventSink : public IWbemObjectSink {
   public:
    explicit WmiEventSink(WmiWorkerThread* parent, quint64 generation);
    virtual ~WmiEventSink();
    void detachParent();

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    STDMETHODIMP Indicate(LONG lObjectCount, IWbemClassObject** apObjArray) override;
    STDMETHODIMP SetStatus(LONG lFlags, HRESULT hResult, BSTR strParam, IWbemClassObject* pObjParam) override;

   private:
    LONG m_refCount;
    WmiWorkerThread* m_parent;
    QMutex m_parentMutex;
    quint64 m_generation;

    bool extractProcessInfo(IWbemClassObject* pObj, DWORD* processId, QString* processName, QString* executablePath);
    QString bstrToQString(BSTR bstr);
};
