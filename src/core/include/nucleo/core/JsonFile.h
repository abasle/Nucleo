#pragma once
#include <QFile>
#include <QJsonObject>
#include <QString>

namespace nucleo {
// Opens a file for reading through the read guard, when one is set (the service sets it: files in users'
// folders, which those users can change, are read only if they and their folders belong to that user; see
// installUserFolderGuard). Every read below goes through it.
bool openForRead(const QString &path, QFile *f, QString *error);
// The service's guard: under <storageRoot>/<user>/, the file actually opened (after symlinks) and each folder
// between it and the user's folder must be owned by that user; the file may also be the service account's.
// Without it (tools programs, nucleo-launch, tests), files open as usual.
void installUserFolderGuard(const QString &storageRoot);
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
