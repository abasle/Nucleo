#pragma once
#include <QJsonObject>
#include <QString>

namespace nucleo {

// project.json (schema 1): the truth for a project.
struct Project {
    static constexpr int kSchema = 1;
    QString app;
    QString user;
    QString folder;  // P<n>_<name>_<ddMMyy>, fixed at creation
    QString name;    // display name, can change
    int number = 0;  // n of P<n>
    QString created;
    QString updated;
    bool archived = false;
    int nextJob = 1; // job numbers are never reused
    QJsonObject info; // the app's own fields (e.g. CREMP's owner name and notes), kept as given
    QJsonObject origin; // a project adopted from another program (docs/adopt.md): what it was there; empty otherwise
    // Not in project.json: a project placed outside the root whose folder is no longer where its link points
    // (moved by hand); listed from the copy in <root>/<user>/.nucleo/placed/ so that it can be re-pointed.
    bool folderMissing = false;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &o, Project *out, QString *error);
};

}
