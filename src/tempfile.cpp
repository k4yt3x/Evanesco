#include "tempfile.h"

#include <windows.h>

#include <QDebug>
#include <QDir>
#include <QUuid>

TempFile::TempFile(const QString& sourcePath) {
    wchar_t directory[32768];
    DWORD length = GetTempPathW(32768, directory);
    if (!length || length >= 32768) {
        m_errorCode = GetLastError();
        return;
    }

    const QString source = QDir::toNativeSeparators(sourcePath);
    for (int attempt = 0; attempt < 3; ++attempt) {
        m_path = QDir(QString::fromWCharArray(directory, length))
                     .filePath("Evanesco-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".dll");
        const QString destination = QDir::toNativeSeparators(m_path);
        if (CopyFileW(
                reinterpret_cast<LPCWSTR>(source.utf16()), reinterpret_cast<LPCWSTR>(destination.utf16()), TRUE
            )) {
            m_valid = true;
            return;
        }
        m_errorCode = GetLastError();
        if (m_errorCode != ERROR_FILE_EXISTS && m_errorCode != ERROR_ALREADY_EXISTS) {
            break;
        }
    }
    m_path.clear();
}

TempFile::~TempFile() {
    if (m_valid && m_remove) {
        const QString path = QDir::toNativeSeparators(m_path);
        if (!DeleteFileW(reinterpret_cast<LPCWSTR>(path.utf16()))) {
            qWarning() << "Could not remove temporary payload" << path << GetLastError();
        }
    }
}
