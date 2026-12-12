#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

namespace nucleo {

// Where a training case goes in mff-ai's training-data bank (docs/ai-examples.md §8): the bank's source app, area and
// task. Every case of the old training store has one.
struct BankTarget {
    QString source;
    QString area;
    QString task;
};
BankTarget bankTarget(const QString &caseName);

// One example of a training record: the image it is of (an index into the record's images) and the example in the
// bank's format, without "raw" (the caller adds the image's bytes).
struct BankExample {
    int image = 0;
    QString kind; // points | boxes | classes | values
    QJsonObject example;
};

// An app's training write made ready for the bank (Engine::prepareTraining).
struct PreparedWrite {
    QJsonValue key;
    QString failed;              // why it cannot be sent (a create or upsert that fails fails a quick request)
    bool update = false;         // "op": "update"
    QString skipped;             // nothing to send, and why
    BankTarget target;
    QList<BankExample> examples;
    QList<QByteArray> raws;      // by image index
};

// A training record (the old store's format 1, or an app's training write whose images carry width and height) as
// bank examples: one per image and label kind (docs/ai-examples.md §8). *notes: why an image gives none.
QList<BankExample> recordExamples(const QJsonObject &record, QStringList *notes);

// The image as the bank takes it: a WebP image (which the old store accepted) made PNG; others unchanged.
bool bankImage(QByteArray *bytes);

// The width and height of an image's bytes (PNG, JPEG, TIFF, WebP through Qt; MRC from its header). false: unknown.
bool imageSize(const QByteArray &bytes, int *width, int *height);

}
