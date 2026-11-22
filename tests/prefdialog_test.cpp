#include <QApplication>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextStream>

#include "prefdialog.h"
#include "settings.h"

bool check(bool condition, const char* message) {
    if (!condition) {
        QTextStream(stderr) << message << Qt::endl;
    }
    return condition;
}

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setOrganizationName("Evanesco-Test");
    if (QFileInfo::exists(QDir(QCoreApplication::applicationDirPath()).filePath("Evanesco.ini"))) {
        check(false, "Refusing preferences test: portable Evanesco.ini exists beside the test executable");
        return 1;
    }
    QTemporaryDir testDir(QDir::current().filePath("preferences-XXXXXX"));
    if (!testDir.isValid()) {
        return 1;
    }
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, testDir.path());
    Settings* settings = Settings::instance();
    settings->setAutohideList({"alpha.exe"});

    QSettings corrupted(QSettings::IniFormat, QSettings::UserScope, "Evanesco-Test", "Evanesco");
    corrupted.setValue("general/refreshInterval", 0.0);
    corrupted.setValue("autohide/maxWindowCreationWaitMs", -1);
    corrupted.sync();
    settings->sync();
    if (!check(
            settings->refreshInterval() >= Settings::kMinRefreshIntervalSeconds &&
                settings->maxWindowCreationWaitMs() >= 0,
            "Invalid persisted timers were accepted"
        )) {
        return 1;
    }
    settings->setRefreshInterval(1.0);
    settings->setMaxWindowCreationWaitMs(3000);
    settings->sync();
    corrupted.sync();
    if (!check(
            corrupted.value("general/refreshInterval").toDouble() == 1.0 &&
                corrupted.value("autohide/maxWindowCreationWaitMs").toInt() == 3000,
            "Saving default timer values did not repair invalid preferences"
        )) {
        return 1;
    }

    {
        PrefDialog dialog;
        auto* input = dialog.findChild<QLineEdit*>("autohideFileNameLineEdit");
        auto* add = dialog.findChild<QPushButton*>("autohideAddPushButton");
        auto* list = dialog.findChild<QListWidget*>("autohideListWidget");
        auto* buttons = dialog.findChild<QDialogButtonBox*>("buttonBox");
        if (!check(input && add && list && buttons, "Preferences controls are missing")) {
            return 1;
        }
        input->setText("beta.exe");
        add->click();
        if (!check(
                list->count() == 2 && settings->autohideList() == QStringList{"alpha.exe"},
                "Adding an entry modified saved settings before Apply"
            )) {
            return 1;
        }
        buttons->button(QDialogButtonBox::Cancel)->click();
        if (!check(settings->autohideList() == QStringList{"alpha.exe"}, "Cancel retained an unapplied entry")) {
            return 1;
        }
    }
    {
        PrefDialog dialog;
        auto* list = dialog.findChild<QListWidget*>("autohideListWidget");
        auto* buttons = dialog.findChild<QDialogButtonBox*>("buttonBox");
        if (!check(list->count() == 1, "Cancel did not restore the original list")) {
            return 1;
        }
        list->item(0)->setText("gamma.exe");
        if (!check(
                settings->autohideList() == QStringList{"alpha.exe"},
                "Editing an entry modified saved settings before Apply"
            )) {
            return 1;
        }
        buttons->button(QDialogButtonBox::Apply)->click();
        if (!check(settings->autohideList() == QStringList{"gamma.exe"}, "Apply did not save the edited entry")) {
            return 1;
        }
        buttons->button(QDialogButtonBox::Cancel)->click();
        if (!check(settings->autohideList() == QStringList{"gamma.exe"}, "Cancel reversed an already applied entry")) {
            return 1;
        }
    }
    {
        PrefDialog dialog;
        auto* list = dialog.findChild<QListWidget*>("autohideListWidget");
        auto* remove = dialog.findChild<QPushButton*>("autohideRemovePushButton");
        auto* buttons = dialog.findChild<QDialogButtonBox*>("buttonBox");
        list->setCurrentRow(0);
        remove->click();
        if (!check(
                list->count() == 0 && settings->autohideList() == QStringList{"gamma.exe"},
                "Removing an entry changed saved settings before Apply"
            )) {
            return 1;
        }
        buttons->button(QDialogButtonBox::Cancel)->click();
        if (!check(settings->autohideList() == QStringList{"gamma.exe"}, "Cancel retained an unapplied removal")) {
            return 1;
        }
    }
    return 0;
}
