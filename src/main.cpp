#include "mainwindow.h"

#include <windows.h>

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QLocale>
#include <QTextStream>
#include <QTranslator>

#include "settings.h"
#include "version.h"
#include "windowhider.h"

enum class Operation {
    None,
    Hide,
    Unhide
};

class Target {
   public:
    static Target fromProcessId(DWORD processId) {
        Target target;
        target.m_type = Type::ProcessId;
        target.m_processId = processId;
        return target;
    }

    static Target fromWindowHandle(HWND windowHandle) {
        Target target;
        target.m_type = Type::WindowHandle;
        target.m_windowHandle = windowHandle;
        return target;
    }

    bool performOperation(Operation operation, QString* errorMessage) const {
        WindowHider::Options options;
        options.hideTaskbarIcon = Settings::instance()->hideTargetTaskbarIcons();
        options.randomizeDllFileName = Settings::instance()->randomizeDllFileName();
        switch (m_type) {
            case Type::ProcessId:
                return operation == Operation::Hide
                           ? WindowHider::HideProcessWindows(m_processId, options, errorMessage)
                           : WindowHider::UnhideProcessWindows(m_processId, options, errorMessage);
            case Type::WindowHandle:
                return operation == Operation::Hide ? WindowHider::HideWindow(m_windowHandle, options, errorMessage)
                                                    : WindowHider::UnhideWindow(m_windowHandle, options, errorMessage);
            default:
                *errorMessage = "Invalid target";
                return false;
        }
    }

    Target() = default;

   private:
    enum class Type {
        Invalid,
        ProcessId,
        WindowHandle
    };
    Type m_type = Type::Invalid;
    union {
        DWORD m_processId;
        HWND m_windowHandle;
    };
};

static void configureApplication(QCoreApplication& app) {
    app.setApplicationName("Evanesco");
    app.setOrganizationName("Evanesco");
    app.setApplicationVersion(kVersion);
}

int main(int argc, char* argv[]) {
    if (argc == 1) {
        QApplication gui(argc, argv);
        configureApplication(gui);
        // The .qm files built from translations/ are embedded under :/i18n.
        QTranslator translator;
        if (QLocale().language() == QLocale::Chinese &&
            translator.load(QLocale(QLocale::Chinese, QLocale::China), "evanesco", "_", ":/i18n")) {
            gui.installTranslator(&translator);
        }
        MainWindow window;
        window.show();
        return gui.exec();
    }

    QCoreApplication app(argc, argv);
    configureApplication(app);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Hide/unhide windows from screen capture and recording.\n\n"
        "Usage:\n"
        "    evanesco [hide|unhide] --process <processId>\n"
        "    evanesco [hide|unhide] --window <windowHandle>\n"
        "    evanesco (Without arguments to launch the GUI)\n\n"
        "Examples:\n"
        "    evanesco hide --process 1234\n"
        "    evanesco unhide --window 12AB34"
    );
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption processOption({"p", "process"}, "Target process by process ID", "processId");
    QCommandLineOption windowOption({"w", "window"}, "Target window by handle (hexadecimal)", "windowHandle");
    parser.addOption(processOption);
    parser.addOption(windowOption);
    parser.process(app);

    QTextStream err(stderr);
    const QStringList positionalArgs = parser.positionalArguments();
    const bool hasProcess = parser.isSet(processOption);
    const bool hasWindow = parser.isSet(windowOption);
    if (positionalArgs.isEmpty()) {
        err << "Specify hide or unhide before the target option, or run without arguments to open the GUI" << Qt::endl;
        return 1;
    }

    if (positionalArgs.size() != 1) {
        err << "Expected exactly one operation: hide or unhide" << Qt::endl;
        return 1;
    }
    Operation operation = Operation::None;
    if (positionalArgs.first().compare("hide", Qt::CaseInsensitive) == 0) {
        operation = Operation::Hide;
    } else if (positionalArgs.first().compare("unhide", Qt::CaseInsensitive) == 0) {
        operation = Operation::Unhide;
    } else {
        err << "Unknown operation: " << positionalArgs.first() << Qt::endl;
        return 1;
    }
    if (hasProcess == hasWindow) {
        err << "Specify either --process or --window, but not both" << Qt::endl;
        return 1;
    }

    Target target;
    if (hasProcess) {
        bool ok = false;
        DWORD processId = parser.value(processOption).toULong(&ok);
        if (!ok || !processId) {
            err << "Invalid process ID: " << parser.value(processOption) << Qt::endl;
            return 1;
        }
        target = Target::fromProcessId(processId);
    } else {
        bool ok = false;
        quintptr handleValue = parser.value(windowOption).toULongLong(&ok, 16);
        if (!ok || !handleValue) {
            err << "Invalid window handle: " << parser.value(windowOption) << Qt::endl;
            return 1;
        }
        target = Target::fromWindowHandle(reinterpret_cast<HWND>(handleValue));
    }

    QString errorMessage;
    if (!target.performOperation(operation, &errorMessage)) {
        err << "Window operation failed: " << errorMessage << Qt::endl;
        return 1;
    }
    return 0;
}
