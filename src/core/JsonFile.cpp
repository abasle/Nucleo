#include "nucleo/core/JsonFile.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nucleo {

namespace {
QString gGuardRoot; // canonical storage root; empty: no guard
}

void installUserFolderGuard(const QString &storageRoot)
{
    gGuardRoot = QFileInfo(storageRoot).canonicalFilePath();
}

bool openForRead(const QString &path, QFile *f, QString *error)
{
    const QString clean = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const QString root = gGuardRoot;
    // The user's part of the path: <root>/<user>/<rest...>. Nucleo's own data (<root>/.nucleo) and paths
    // outside the root are opened as usual.
    QString user;
    int depth = 0; // folders between the user's folder and the file
    if (!root.isEmpty() && clean.startsWith(root + QLatin1Char('/'))) {
        const QStringList parts = clean.mid(root.size() + 1).split(QLatin1Char('/'));
        if (parts.size() >= 2 && !parts.first().startsWith(QLatin1Char('.'))) {
            user = parts.first();
            depth = int(parts.size()) - 2;
        }
    }
    if (user.isEmpty()) {
        f->setFileName(path);
        if (f->open(QIODevice::ReadOnly)) return true;
        if (error) *error = QStringLiteral("cannot open %1: %2").arg(path, f->errorString());
        return false;
    }
    auto refuse = [&](const QString &why) {
        if (error) *error = QStringLiteral("refused %1: %2").arg(path, why);
        return false;
    };
    const struct passwd *pw = ::getpwnam(user.toLocal8Bit().constData());
    if (!pw) return refuse(QStringLiteral("no user %1").arg(user));
    const uid_t uid = pw->pw_uid;
    // O_NOFOLLOW: the file itself is not a link; then what was opened is checked, not the name (no race).
    const int fd = ::open(QFile::encodeName(clean).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (error) *error = QStringLiteral("cannot open %1: %2").arg(path, QString::fromLocal8Bit(strerror(errno)));
        return false;
    }
    struct stat st;
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_uid != uid && st.st_uid != ::getuid())) {
        ::close(fd);
        return refuse(QStringLiteral("not a regular file of %1").arg(user));
    }
    const QString real = QFileInfo(QStringLiteral("/proc/self/fd/%1").arg(fd)).symLinkTarget();
    QString dir = QFileInfo(real).path();
    for (int i = 0; i < depth; ++i) {
        struct stat ds;
        if (::lstat(QFile::encodeName(dir).constData(), &ds) != 0 || !S_ISDIR(ds.st_mode) || ds.st_uid != uid) {
            ::close(fd);
            return refuse(QStringLiteral("%1 is not a folder of %2").arg(dir, user));
        }
        dir = QFileInfo(dir).path();
    }
    if (!f->open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return refuse(f->errorString());
    }
    return true;
}

bool readJsonObject(const QString &path, QJsonObject *out, QString *error)
{
    QFile f;
    if (!openForRead(path, &f, error)) return false;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = QStringLiteral("invalid JSON in %1: %2").arg(path, pe.errorString());
        return false;
    }
    *out = doc.object();
    return true;
}

bool writeJsonAtomic(const QString &path, const QJsonObject &obj, QString *error)
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("cannot write %1: %2").arg(path, f.errorString());
        return false;
    }
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    if (!f.flush() || ::fsync(f.handle()) != 0) {
        f.cancelWriting();
        if (error) *error = QStringLiteral("cannot flush %1").arg(path);
        return false;
    }
    if (!f.commit()) {
        if (error) *error = QStringLiteral("cannot commit %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}

bool appendText(const QString &path, const QString &text, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (error) *error = QStringLiteral("cannot append to %1: %2").arg(path, f.errorString());
        return false;
    }
    const QByteArray bytes = text.toUtf8();
    if (f.write(bytes) != bytes.size()) {
        if (error) *error = QStringLiteral("short write to %1").arg(path);
        return false;
    }
    return true;
}

bool appendJsonLine(const QString &path, const QJsonObject &obj, QString *error)
{
    return appendText(path, QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)) + QLatin1Char('\n'), error);
}

QString fileSha1(const QString &path)
{
    QFile f;
    if (!openForRead(path, &f, nullptr))
        return {};
    QCryptographicHash h(QCryptographicHash::Sha1);
    h.addData(&f);
    return QString::fromLatin1(h.result().toHex());
}

}
