#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace nucleo::tools {

// The answer of a quick request that a screen uses (docs/ui-screens.md §4.4):
//   {"ok", "message", "errors": {objectName: text}, "result", "events": [names]}
// A refusal is an answer (the request returns true, HTTP 200 with "ok": false), not a failure of the program:
//   ScreenAnswer a;
//   if (alreadyScored) a.fieldError("score3", "already scored"), a.fail("This drop is already scored by you.");
//   else { a.setResult({{"next_drop", next}}); a.addEvent("scores.changed"); }
//   *result = a.toJson(); return true;
// The program re-checks everything it is sent: nothing from a browser is trusted.
class ScreenAnswer {
public:
    void fail(const QString &message) { m_ok = false; m_message = message; }
    void fieldError(const QString &objectName, const QString &text) { m_ok = false; m_errors.insert(objectName, text); }
    void setMessage(const QString &message) { m_message = message; }
    void setResult(const QJsonObject &result) { m_result = result; }
    // An app event other open pages refresh on (a read's "refresh": {"events": [...]}).
    void addEvent(const QString &name) { m_events.append(name); }
    bool ok() const { return m_ok; }
    QJsonObject toJson() const
    {
        QJsonObject o{{"ok", m_ok}, {"result", m_result}};
        if (!m_message.isEmpty()) o.insert("message", m_message);
        if (!m_errors.isEmpty()) o.insert("errors", m_errors);
        if (!m_events.isEmpty()) o.insert("events", m_events);
        return o;
    }

private:
    bool m_ok = true;
    QString m_message;
    QJsonObject m_errors;
    QJsonObject m_result;
    QJsonArray m_events;
};

}
