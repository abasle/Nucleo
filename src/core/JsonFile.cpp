#include "nucleo/core/JsonFile.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <unistd.h>

namespace nucleo {

bool readJsonObject(const QString &path, QJsonObject *out, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot open %1: %2").arg(path, f.errorString());
        return false;
    }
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
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash h(QCryptographicHash::Sha1);
    h.addData(&f);
    return QString::fromLatin1(h.result().toHex());
}

}
