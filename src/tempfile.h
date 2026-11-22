#pragma once

#include <QString>

class TempFile {
   public:
    explicit TempFile(const QString& sourcePath);
    ~TempFile();

    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;

    bool isValid() const { return m_valid; }
    QString path() const { return m_path; }
    unsigned long errorCode() const { return m_errorCode; }
    void retain() { m_remove = false; }

   private:
    QString m_path;
    unsigned long m_errorCode = 0;
    bool m_valid = false;
    bool m_remove = true;
};
