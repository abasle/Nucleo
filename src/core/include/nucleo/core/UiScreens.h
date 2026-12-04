#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace nucleo {

// Qt Creator .ui files as MFF screens (docs/ui-screens.md): the converter (§2, §3) and the build check (§4.8).
namespace screens {

inline constexpr int kFormat = 1; // screen description and bindings format

struct Messages {
    QStringList errors;   // stop the build
    QStringList warnings; // reported only
};

struct ConvertOptions {
    QString app;
    QString programVersion;
    QSet<QString> privateWidgets;          // objectNames whose static text and items are never written (bindings "private")
    QHash<QString, QString> resources;     // ":/prefix/alias" -> file on disk (from the program's .qrc files)
};

struct Screen {
    QString id;          // the .ui file's base name
    QString formClass;   // the .ui's <class> (what a promoted widget names to include this screen)
    QJsonObject description;
    QHash<QString, QString> icons; // "icons/<file>" in the description -> file on disk to copy
};

// One .ui file to a screen description (format 1). Errors name the file and the widget, never a secret's value.
bool convertUi(const QByteArray &xml, const QString &fileName, const ConvertOptions &options, Screen *out, Messages *messages);

// Second pass over a program's screens: a promoted widget whose class is another screen's form class becomes an
// include of that screen (§3.1). Include cycles are errors.
void resolveIncludes(QList<Screen> &screens, Messages *messages);

// ":/prefix/alias" -> absolute file, from a .qrc file.
bool readQrc(const QString &qrcFile, QHash<QString, QString> *resources, QString *error);

// What the build check knows about the program (from its registration and task files).
struct ProgramInfo {
    QString app;
    QStringList quickRequests;
    QStringList tasks;
    QStringList fileRoots;
    QStringList commands;   // instrument programs: the commands their agent publishes
    bool instrument = false;
};

// Checks every screen's bindings against its description and the program (§4.8). bindings: screen id -> JSON.
void checkBindings(const QList<Screen> &screens, const QHash<QString, QJsonObject> &bindings, const ProgramInfo &program,
                   Messages *messages);

// Objectnames marked "private" in a bindings file (needed before converting).
QSet<QString> privateWidgets(const QJsonObject &bindings);

// What a screen lets a client do (§5.6): quick requests, tasks, commands and file roots named in its bindings and in
// the bindings of the screens it includes or repeats.
struct AllowList {
    QSet<QString> quick;
    QSet<QString> tasks;
    QSet<QString> commands;
    QSet<QString> roots;
    QSet<QString> screens; // the screen itself and every screen it includes or repeats (their descriptions are served under it)
};
AllowList allowList(const QString &screen, const QHash<QString, QJsonObject> &descriptions, const QHash<QString, QJsonObject> &bindings);

}
}
