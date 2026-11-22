#include "prefdialog.h"
#include "ui_prefdialog.h"

#include <QApplication>
#include <QFileDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>

#include "randutils.h"
#include "settings.h"

PrefDialog::PrefDialog(QWidget* parent) : QDialog(parent), ui(new Ui::PrefDialog) {
    ui->setupUi(this);

    // Get settings instance
    settings = Settings::instance();

    // Connect button box signals
    connect(ui->buttonBox, &QDialogButtonBox::accepted, this, &PrefDialog::onOkClicked);
    connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &PrefDialog::onCancelClicked);
    connect(ui->buttonBox->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, &PrefDialog::onApplyClicked);

    // Connect reset button
    connect(ui->resetPushButton, &QPushButton::clicked, this, &PrefDialog::resetToDefaults);

    // Connect autohide tab signals
    connect(ui->autohideAddPushButton, &QPushButton::clicked, this, &PrefDialog::onAutohideAddClicked);
    connect(ui->autohideRemovePushButton, &QPushButton::clicked, this, &PrefDialog::onAutohideRemoveClicked);
    connect(ui->autohideSelectFilePushButton, &QPushButton::clicked, this, &PrefDialog::onAutohideSelectFileClicked);
    connect(ui->autohideListWidget, &QListWidget::itemChanged, this, &PrefDialog::onAutohideItemChanged);
    connect(ui->autohideListWidget, &QListWidget::currentRowChanged, this, [this](int currentRow) {
        ui->autohideRemovePushButton->setEnabled(currentRow >= 0);
    });
    connect(ui->autohideFileNameLineEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        ui->autohideAddPushButton->setEnabled(!text.trimmed().isEmpty());
    });

    connect(settings, &Settings::hideFromScreenCaptureChanged, this, [this](bool enabled) {
        SetWindowDisplayAffinity(reinterpret_cast<HWND>(winId()), enabled ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
    });

    connect(
        ui->autoRefreshCheckBox, &QCheckBox::toggled, ui->autoRefreshIntervalDoubleSpinBox, &QDoubleSpinBox::setEnabled
    );
    connect(ui->enableTrayIconCheckBox, &QCheckBox::toggled, ui->closeToTrayCheckBox, &QCheckBox::setEnabled);

    ui->autoRefreshIntervalDoubleSpinBox->setRange(
        Settings::kMinRefreshIntervalSeconds, Settings::kMaxRefreshIntervalSeconds
    );
    ui->maxWindowCreationWaitMsSpinBox->setRange(0, Settings::kMaxWindowCreationWaitMs);
    loadSettings();
}

PrefDialog::~PrefDialog() {
    delete ui;
}

void PrefDialog::loadSettings() {
    // Load settings from Settings singleton
    ui->autoRefreshCheckBox->setChecked(settings->autoRefresh());
    ui->autoRefreshIntervalDoubleSpinBox->setValue(settings->refreshInterval());
    ui->autoRefreshIntervalDoubleSpinBox->setEnabled(settings->autoRefresh());
    ui->hideFromScreenCaptureCheckBox->setChecked(settings->hideFromScreenCapture());
    ui->randomizeWindowTitlesCheckBox->setChecked(settings->randomizeWindowTitles());
    ui->randomizeTrayIconCheckBox->setChecked(settings->randomizeTrayIcon());
    ui->enableTrayIconCheckBox->setChecked(settings->enableTrayIcon());
    ui->closeToTrayCheckBox->setChecked(settings->closeToTray());
    ui->maxWindowCreationWaitMsSpinBox->setValue(settings->maxWindowCreationWaitMs());
    ui->hideTaskbarIconCheckBox->setChecked(settings->hideTaskbarIcon());
    ui->randomizeDllFileNameCheckBox->setChecked(settings->randomizeDllFileName());
    ui->hideTargetTaskbarIconsCheckBox->setChecked(settings->hideTargetTaskbarIcons());
    ui->enableAutohideCheckBox->setChecked(settings->autohideEnabled());
    ui->autohideNotifyCheckBox->setChecked(settings->autohideNotify());
    ui->hideAutohideProcessesOnStartCheckBox->setChecked(settings->hideAutohideProcessesOnStart());
    ui->autohideAddPushButton->setEnabled(!ui->autohideFileNameLineEdit->text().trimmed().isEmpty());
    updateAutohideList();

    ui->closeToTrayCheckBox->setEnabled(ui->enableTrayIconCheckBox->isChecked());
}

void PrefDialog::saveSettings() {
    // Save current UI values to settings
    settings->setAutoRefresh(ui->autoRefreshCheckBox->isChecked());
    settings->setRefreshInterval(ui->autoRefreshIntervalDoubleSpinBox->value());
    settings->setHideFromScreenCapture(ui->hideFromScreenCaptureCheckBox->isChecked());
    settings->setRandomizeWindowTitles(ui->randomizeWindowTitlesCheckBox->isChecked());
    settings->setRandomizeTrayIcon(ui->randomizeTrayIconCheckBox->isChecked());
    settings->setEnableTrayIcon(ui->enableTrayIconCheckBox->isChecked());
    settings->setCloseToTray(ui->closeToTrayCheckBox->isChecked());
    settings->setMaxWindowCreationWaitMs(ui->maxWindowCreationWaitMsSpinBox->value());
    settings->setHideTaskbarIcon(ui->hideTaskbarIconCheckBox->isChecked());
    settings->setRandomizeDllFileName(ui->randomizeDllFileNameCheckBox->isChecked());
    settings->setHideTargetTaskbarIcons(ui->hideTargetTaskbarIconsCheckBox->isChecked());
    settings->setAutohideEnabled(ui->enableAutohideCheckBox->isChecked());
    settings->setAutohideNotify(ui->autohideNotifyCheckBox->isChecked());
    settings->setHideAutohideProcessesOnStart(ui->hideAutohideProcessesOnStartCheckBox->isChecked());
    settings->setAutohideList(getAllAutohideEntries());

    // Force write to disk
    settings->sync();
}

void PrefDialog::resetToDefaults() {
    // Show confirmation dialog
    QMessageBox::StandardButton reply = QMessageBox::question(
        this,
        "Reset Preferences",
        "Are you sure you want to reset all preferences to their default values?\n\nThis action cannot be undone.",
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No
    );

    if (reply == QMessageBox::Yes) {
        // Reset to default values using Settings
        settings->resetToDefaults();

        // Update UI to reflect defaults
        loadSettings();
    }
}

void PrefDialog::onOkClicked() {
    saveSettings();
    accept();
}

void PrefDialog::onApplyClicked() {
    saveSettings();
    // Don't close dialog, just apply changes
}

void PrefDialog::onCancelClicked() {
    // Reload settings to discard any changes
    loadSettings();
    reject();
}

void PrefDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);

    Settings* settings = Settings::instance();

    SetWindowDisplayAffinity(
        reinterpret_cast<HWND>(winId()), settings->hideFromScreenCapture() ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE
    );

    // Apply randomized title when dialog is shown
    if (settings->randomizeWindowTitles()) {
        this->setWindowTitle(RandUtils::generateRandomTitle());
    }
}

void PrefDialog::updateAutohideList() {
    QSignalBlocker blocker(ui->autohideListWidget);
    ui->autohideListWidget->clear();

    QStringList entries = settings->autohideList();
    for (const QString& entry : entries) {
        addAutohideEntry(entry);
    }

    // Update remove button state
    ui->autohideRemovePushButton->setEnabled(ui->autohideListWidget->currentRow() >= 0);
}

void PrefDialog::addAutohideEntry(const QString& entry) {
    QListWidgetItem* item = new QListWidgetItem(entry);
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    item->setData(Qt::UserRole, entry);
    ui->autohideListWidget->addItem(item);
}

QStringList PrefDialog::getAllAutohideEntries() const {
    QStringList entries;
    for (int i = 0; i < ui->autohideListWidget->count(); ++i) {
        QListWidgetItem* item = ui->autohideListWidget->item(i);
        if (item) {
            QString text = item->text().trimmed();
            if (!text.isEmpty()) {
                entries.append(text);
            }
        }
    }
    return entries;
}

void PrefDialog::onAutohideAddClicked() {
    QString entry = ui->autohideFileNameLineEdit->text().trimmed();

    if (entry.isEmpty()) {
        QMessageBox::warning(this, "Empty Entry", "Please enter a filename or path, or use the Select File button.");
        return;
    }

    if (getAllAutohideEntries().contains(entry, Qt::CaseInsensitive)) {
        QMessageBox::information(
            this, "Duplicate Entry", QString("The entry '%1' already exists in the list.").arg(entry)
        );
        return;
    }

    addAutohideEntry(entry);
    ui->autohideListWidget->setCurrentRow(ui->autohideListWidget->count() - 1);
    ui->autohideFileNameLineEdit->clear();
}

void PrefDialog::onAutohideSelectFileClicked() {
    QString filePath =
        QFileDialog::getOpenFileName(this, "Select Executable File", "", "Executable Files (*.exe);;All Files (*.*)");

    if (!filePath.isEmpty()) {
        ui->autohideFileNameLineEdit->setText(filePath);
    }
}

void PrefDialog::onAutohideRemoveClicked() {
    int currentRow = ui->autohideListWidget->currentRow();
    if (currentRow < 0) {
        return;
    }

    delete ui->autohideListWidget->takeItem(currentRow);
}

void PrefDialog::onAutohideItemChanged(QListWidgetItem* item) {
    if (!item) {
        return;
    }

    QString newText = item->text().trimmed();
    QString previousText = item->data(Qt::UserRole).toString();
    bool duplicate = false;
    for (int i = 0; i < ui->autohideListWidget->count(); ++i) {
        const QListWidgetItem* other = ui->autohideListWidget->item(i);
        if (other != item && other->text().trimmed().compare(newText, Qt::CaseInsensitive) == 0) {
            duplicate = true;
            break;
        }
    }

    if (newText.isEmpty() || duplicate) {
        {
            QSignalBlocker blocker(ui->autohideListWidget);
            item->setText(previousText);
        }
        if (newText.isEmpty()) {
            QMessageBox::warning(this, "Invalid Entry", "Entry cannot be empty.");
        } else {
            QMessageBox::warning(
                this, "Duplicate Entry", QString("The entry '%1' already exists in the list.").arg(newText)
            );
        }
        return;
    }

    QSignalBlocker blocker(ui->autohideListWidget);
    item->setText(newText);
    item->setData(Qt::UserRole, newText);
}
