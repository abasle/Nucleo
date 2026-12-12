#pragma once
#include "Result.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrlQuery>

namespace nucleo {

// Who writes or changes a training record, and how it came (docs/training-store.md §5).
struct TrainingActor {
    QString person;     // marked_by / updated_by; empty: not known (an agent's unknown operator)
    QString via;        // quick:<name> | job:<user>/<project>/<job> | client:<name> | agent:<instrument> | munge:<user>
    QString app;        // the writing app (quick requests and jobs)
    QString instrument; // the writing instrument agent
    QString client;     // the writing service client
};

struct TrainingSettings {
    QString root;          // [training] root; empty: the store is off
    QStringList reviewers; // [training] reviewers (admins review too)
    qint64 maxImageMb = 64;
};

// The AI training-data store (docs/training-store.md): images by SHA-256, one folder per record with record.json
// (the truth), events.jsonl, history.jsonl and revisions/, and a SQLite index rebuilt from the folders.
// Single-threaded: the service's event loop calls it.
class TrainingStore {
public:
    explicit TrainingStore(TrainingSettings settings);
    ~TrainingStore();
    TrainingStore(const TrainingStore &) = delete;
    TrainingStore &operator=(const TrainingStore &) = delete;

    // Makes the folders, checks format.json, opens the index (rebuilt from the folders when it is new).
    bool open(QString *error);
    const TrainingSettings &settings() const { return m_settings; }

    // ---- images (§4.2)
    // Stores the image (or finds it stored). *info: sha256, type, width, height, bytes, new.
    Result putImage(const QByteArray &bytes, const QString &by, QJsonObject *info);
    // One chunk {sha256, type, size, offset, b64}, or {sha256} alone for where to resume.
    Result putChunk(const QJsonObject &body, const QString &by, QJsonObject *answer);
    // The stored bytes (max 0), or a scaled JPEG (max 256, 512, 1024 or 2048).
    Result readImage(const QString &sha256, int max, QByteArray *bytes, QString *contentType);
    bool imageInfo(const QString &sha256, QJsonObject *info) const;
    // Whether a record marked by this person uses the image.
    bool imageMarkedBy(const QString &sha256, const QString &person) const;

    // ---- records (§3, §4.1)
    // Checks a write ({op, case, key, ...fields}, images named by sha256) without writing it.
    Result checkWrite(const QJsonObject &w, const TrainingActor &a) const;
    // *answer: {"result": created|updated|unchanged|skipped, "record"?, "id"?, "key"}.
    Result write(const QJsonObject &w, const TrainingActor &a, QJsonObject *answer);
    Result get(const QString &id, QJsonObject *record) const;
    Result findKey(const QString &caseName, const QString &key, QString *id) const;
    // onlyMarkedBy (not empty): the caller sees only the records they marked.
    Result list(const QUrlQuery &q, const QString &onlyMarkedBy, QJsonObject *answer) const;
    Result events(const QString &id, int after, int limit, QJsonObject *answer) const;
    Result history(const QString &id, QJsonObject *answer) const;
    Result revision(const QString &id, int n, QJsonObject *record) const;
    // A reviewer's edit: {revision, note?, ...fields} (status "edited").
    Result reviewEdit(const QString &id, const QJsonObject &body, const QString &by, const QString &via, QJsonObject *record);
    // {revision, status: validated|rejected|unchecked, note?}.
    Result validate(const QString &id, const QJsonObject &body, const QString &by, const QString &via, QJsonObject *record);
    // An episode's frames and steps: {images?: [{index, sha256, ...}], events?: [{index, time, kind, data}]}.
    Result append(const QString &id, const QJsonObject &body, const TrainingActor &a, QJsonObject *answer);
    Result complete(const QString &id, const TrainingActor &a, QJsonObject *record);

    // Rebuilds the index from the folders. Removes nothing: the store is kept as it is (docs/ai-examples.md §8).
    QJsonObject check();

private:
    struct Prepared;
    Result prepare(const QJsonObject &w, const TrainingActor &a, Prepared *p) const;
    Result normalizeFields(const QJsonObject &caseDef, const QJsonObject &in, bool review, QJsonObject *out) const;
    Result checkRecord(const QJsonObject &caseDef, const QJsonObject &rec, bool completing) const;
    Result normalizeImage(const QJsonObject &in, QJsonObject *out) const;
    bool sameWriter(const QJsonObject &rec, const TrainingActor &a) const;
    Result load(const QString &id, QJsonObject *rec, QString *folder) const;
    bool save(const QJsonObject &rec, const QString &folder, const QJsonObject &historyLine, bool snapshot, QString *error);
    bool index(const QJsonObject &rec, const QString &folder, QString *error);
    QString imagePath(const QString &sha256, const QString &type) const;
    QString imageJsonPath(const QString &sha256) const;
    Result storeImageFile(const QString &tempPath, const QString &sha256, const QString &by, QJsonObject *info);
    QStringList readLines(const QString &path) const;

    TrainingSettings m_settings;
    QString m_conn; // SQLite connection name
    bool m_open = false;
};

}
