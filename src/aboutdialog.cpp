#include "aboutdialog.h"
#include "ui_aboutdialog.h"

#include "randutils.h"
#include "settings.h"

AboutDialog::AboutDialog(QWidget* parent, QString version) : QDialog(parent), ui(new Ui::AboutDialog) {
    ui->setupUi(this);
    ui->titleLabel->setText("Evanesco " + version);
    connect(Settings::instance(), &Settings::hideFromScreenCaptureChanged, this, [this](bool enabled) {
        SetWindowDisplayAffinity(reinterpret_cast<HWND>(winId()), enabled ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
    });
}

AboutDialog::~AboutDialog() {
    delete ui;
}

void AboutDialog::showEvent(QShowEvent* event) {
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
