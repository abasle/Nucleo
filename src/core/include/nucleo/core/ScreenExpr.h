#pragma once
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <memory>

namespace nucleo {

// The expression language of screen bindings (docs/ui-screens.md §4.3, grammar 1). No JavaScript, no eval:
// a small parser shared by the build check (nucleo-uic) and by the tests that core's renderer also runs
// (tests/screens/expressions.json).
class ScreenExpr {
public:
    static constexpr int kGrammar = 1;

    struct Node;
    // Parses `text`; on failure returns false with *error ("at <column>: <reason>").
    bool parse(const QString &text, QString *error);
    bool isValid() const { return m_root != nullptr; }

    // The references the expression makes, as written: "$plate", "$job.state", "$it.picture", "reads.wells.wells",
    // "state.magnification", "lease.mine", "vars.x".
    QStringList references() const;

    // Evaluates against an environment: {"vars": {...}, "widgets": {...}, "reads": {...}, "state": {...},
    // "lease": {...}, "it": <item>, "<repeat as>": <item>}. "$name" is a var, else a widget value, else a
    // top-level key of the environment (a repeat's item). A path that does not resolve is null.
    QJsonValue evaluate(const QJsonValue &env) const;
    // Truth of a value as conditions use it: null, false, 0, "" and [] are false.
    static bool truthy(const QJsonValue &v);

    ScreenExpr();
    ~ScreenExpr();
    ScreenExpr(ScreenExpr &&) noexcept;
    ScreenExpr &operator=(ScreenExpr &&) noexcept;

private:
    std::shared_ptr<Node> m_root;
};

}
