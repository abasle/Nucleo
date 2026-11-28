#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

// The commands an instrument program offers, with their argument checks (docs/instrument-apps.md §5).
// The same registry answers the local link (GUI, CLI) and the remote one (Nucleo); a command is
// offered remotely only when it is marked remote, and a remote control command only runs while the
// remote side may control (lease held, the local operator has not taken control).
namespace nucleo::app {

struct ArgSpec {
    QString name;
    QString type = QStringLiteral("number"); // int, number, bool, string, object, array
    bool required = true;
    std::optional<double> min, max;           // int and number
    QStringList choices;                      // string
    int maxLength = 1024;                     // string
    QString description;
};

struct CommandSpec {
    QString name;
    QString description;
    QList<ArgSpec> args;
    bool control = true;  // changes the instrument (false: reads only)
    bool remote = false;  // may be sent through Nucleo
};

enum class Source { Local, Remote };

struct CallContext {
    Source source = Source::Local;
    QString client;     // "local:<n>" or "nucleo"
    QString by;         // remote: Unix user of the controller
    QString onBehalfOf; // remote: web user or AI
    QString commandId;  // remote: Nucleo's command id
};

using Reply = std::function<void(bool ok, const QJsonObject &result, const QString &error)>;
using CommandHandler = std::function<void(const QJsonObject &args, const CallContext &ctx, Reply reply)>;

class CommandRegistry {
public:
    void add(const CommandSpec &spec, CommandHandler handler);
    const CommandSpec *find(const QString &name) const;
    QStringList names() const;

    // Remote control commands are refused while this returns false (no lease, or local control taken).
    void setRemoteControlAllowed(std::function<bool()> allowed) { m_remoteControl = std::move(allowed); }

    // Checks name, source and arguments; on success the handler runs and answers through reply.
    // Every refusal is an answer, never an exception.
    void execute(const QString &name, const QJsonObject &args, const CallContext &ctx, const Reply &reply) const;
    bool validate(const QString &name, const QJsonObject &args, const CallContext &ctx, QString *error) const;

    // The list published to Nucleo in hello: remote commands only, [{name, description, control, args: [{name, type, range}]}].
    QJsonArray published() const;
    // Every command, for the local clients.
    QJsonArray all() const;

private:
    struct Entry { CommandSpec spec; CommandHandler handler; };
    QList<Entry> m_entries;
    std::function<bool()> m_remoteControl;
};

}
