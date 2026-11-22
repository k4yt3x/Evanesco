#pragma once

// clang-format off
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
// clang-format on

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QDoubleSpinBox>
#include <QFileIconProvider>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QMainWindow>
#include <QMessageBox>
#include <QModelIndex>
#include <QPair>
#include <QPushButton>
#include <QSet>
#include <QShowEvent>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>

#include "autohider.h"

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

struct ProcessInfo {
    DWORD pid;
    QString processName;
    QString architecture;
    QIcon icon;
    QString executablePath;
};

struct WindowInfo {
    HWND windowHandle;
    QString windowTitle;
    QIcon icon;
    DWORD processId;
    QString architecture;
};

struct WindowOperationInfo {
    QString processName;
    DWORD pid = 0;
    HWND hwnd = nullptr;
    bool isValid = false;
    QString errorMessage;
};

class MainWindow : public QMainWindow {
    Q_OBJECT

   public:
    MainWindow(QWidget* parent = nullptr);
    ~MainWindow();

   protected:
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void setVisible(bool visible) override;

   private slots:
    void onAutomaticRefreshToggled(bool enabled);
    void onRefreshIntervalChanged(double value);
    void onHideFromScreenCaptureChanged(bool enabled);
    void onRandomizeWindowTitlesChanged(bool enabled);
    void onRandomizeTrayIconChanged(bool enabled);
    void onEnableTrayIconChanged(bool enabled);
    void onHideTaskbarIconChanged(bool enabled);
    void showNotification(const QString& title, const QString& message);
    void iconActivated(QSystemTrayIcon::ActivationReason reason);

   private:
    Ui::MainWindow* ui;
    QTimer* refreshTimer;
    Autohider* m_autohideWatcher;

    // System tray icon
    QSystemTrayIcon* m_trayIcon;
    QMenu* m_trayIconMenu;
    QAction* m_restoreAction;
    QAction* m_quitAction;
    bool m_isQuitting;
    bool m_trayIconHintShown;

    // Cached data for filtering
    QList<WindowInfo> allWindows;
    QList<ProcessInfo> allProcesses;

    // Sort state for table restoration
    struct SortState {
        bool wasEnabled = false;
        int column = -1;
        Qt::SortOrder order = Qt::AscendingOrder;
    };

    void createTrayIcon();

    // Table setup methods
    void setupWindowsTable();
    void setupProcessesTable();

    // Window operation methods
    void performWindowOperation(bool hideOperation);
    void hideAllWindows();
    void unhideAllWindows();
    void selectAll();
    void clearSelection();
    QSet<int> getSelectedRows();
    WindowOperationInfo extractWindowInfo(int row);
    void performSingleWindowOperation(
        int row,
        bool hideOperation,
        int& successCount,
        int& failureCount,
        QStringList& failedProcesses,
        QStringList& failureReasons
    );
    void showOperationResult(
        bool hideOperation,
        int successCount,
        int failureCount,
        const QStringList& failedProcesses,
        const QStringList& failureReasons
    );

    // Refresh methods
    void refreshCurrentTable();
    void refreshWindowsList();
    void refreshProcessList();

    // Filter methods
    void filterWindowsTable(const QString& filterText);
    void filterProcessesTable(const QString& filterText);
    void applyWindowsFilter();
    void applyProcessesFilter();
    QSet<QPair<quintptr, DWORD>> getSelectedWindowHandles() const;
    QSet<DWORD> getSelectedProcessPIDs() const;
    void restoreWindowSelection(const QSet<QPair<quintptr, DWORD>>& selectedHandles);
    void restoreProcessSelection(const QSet<DWORD>& selectedPIDs);
    SortState captureSortState(const QTableWidget* table) const;
    void restoreSortState(QTableWidget* table, const SortState& sortState) const;

    // Data collection methods
    QList<ProcessInfo> getRunningProcesses();
    QList<WindowInfo> getRunningWindows();
    QIcon getProcessIcon(const QString& executablePath);

    // Utility methods
    QTableWidget* getCurrentTable() const;
    bool isWindowsTabActive() const;
    void setRowBackgroundColor(QTableWidget* table, int row, const QColor& color);

    // Static callback for EnumWindows
    static BOOL CALLBACK EnumWindowsCallback(HWND hwnd, LPARAM lParam);

    // Store original title for restoration
    QString originalMainWindowTitle;

    // Constants
    static const QColor kHiddenWindowBackgroundColor;
};
