#pragma once
#include <QJsonObject>
#include <QString>

namespace nucleo {
// Reads a JSON object file. Returns false and sets *error when missing or invalid.
bool readJsonObject(const QString &path, QJsonObject *out, QString *error);
// Writes path.tmp-style through QSaveFile, fsyncs, renames. Indented.
bool writeJsonAtomic(const QString &path, const QJsonObject &obj, QString *error);
// Appends one compact JSON line (events.jsonl, requests.jsonl, live.jsonl).
bool appendJsonLine(const QString &path, const QJsonObject &obj, QString *error);
// Appends text to a file (creating it).
bool appendText(const QString &path, const QString &text, QString *error);
// SHA-1 (hex) of a file's bytes; empty when unreadable.
QString fileSha1(const QString &path);
}
