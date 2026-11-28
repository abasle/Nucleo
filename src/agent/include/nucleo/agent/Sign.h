#pragma once
#include <QByteArray>
#include <QString>

// Request signature of the instrument agent API (docs/instrument-agent.md §3).
namespace nucleo::agent {

// Base64( HMAC-SHA256( key, METHOD \n PATH \n ts \n nonce \n hex(SHA-256(body)) ) )
QByteArray signature(const QByteArray &key, const QByteArray &method, const QByteArray &path, qint64 ts,
                     const QByteArray &nonce, const QByteArray &body);

// The Authorization header value: "Nucleo-HMAC instrument=<name>, ts=<ts>, nonce=<nonce>, sig=<sig>".
QByteArray authorization(const QString &instrument, const QByteArray &key, const QByteArray &method, const QByteArray &path,
                         qint64 ts, const QByteArray &nonce, const QByteArray &body);

// Reads a key file (one line of base64, at least 32 bytes once decoded). The key is never logged.
bool readKeyFile(const QString &path, QByteArray *key, QString *error);

}
