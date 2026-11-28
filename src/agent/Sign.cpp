#include "nucleo/agent/Sign.h"

#include <QCryptographicHash>
#include <QFile>
#include <QMessageAuthenticationCode>

namespace nucleo::agent {

QByteArray signature(const QByteArray &key, const QByteArray &method, const QByteArray &path, qint64 ts,
                     const QByteArray &nonce, const QByteArray &body)
{
    const QByteArray canonical = method + '\n' + path + '\n' + QByteArray::number(ts) + '\n' + nonce + '\n'
                                 + QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
    return QMessageAuthenticationCode::hash(canonical, key, QCryptographicHash::Sha256).toBase64();
}

QByteArray authorization(const QString &instrument, const QByteArray &key, const QByteArray &method, const QByteArray &path,
                         qint64 ts, const QByteArray &nonce, const QByteArray &body)
{
    return "Nucleo-HMAC instrument=" + instrument.toUtf8() + ", ts=" + QByteArray::number(ts) + ", nonce=" + nonce
           + ", sig=" + signature(key, method, path, ts, nonce, body);
}

bool readKeyFile(const QString &path, QByteArray *key, QString *error)
{
    QFile f(path);
    if (path.isEmpty() || !f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot read the key file %1").arg(path);
        return false;
    }
    const auto decoded = QByteArray::fromBase64Encoding(f.readAll().trimmed(), QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.size() < 32) {
        if (error) *error = QStringLiteral("the key file %1 must hold at least 32 bytes as one line of base64").arg(path);
        return false;
    }
    *key = decoded.decoded;
    return true;
}

}
