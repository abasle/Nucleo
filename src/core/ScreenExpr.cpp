#include "nucleo/core/ScreenExpr.h"

#include <QJsonArray>
#include <QJsonObject>
#include <cmath>

namespace nucleo {

struct ScreenExpr::Node {
    enum Kind { Literal, Ref, List, Not, And, Or, Cmp, In, Func } kind = Literal;
    QJsonValue value;              // Literal
    QString root;                  // Ref: "$name", "$it", "reads", "state", "lease", "vars"
    QList<QJsonValue> steps;       // Ref: field names (string) or indexes (number)
    QString op;                    // Cmp: == != < > <= >=; Func: name
    QList<std::shared_ptr<Node>> kids;
    QString text() const
    {
        QString t = root;
        for (const QJsonValue &s : steps) t += s.isString() ? QLatin1Char('.') + s.toString() : QStringLiteral("[%1]").arg(s.toInt());
        return t;
    }
};

namespace {

struct Token {
    enum Kind { End, Ident, Dollar, Number, String, Op, Punct } kind = End;
    QString text;
    double number = 0;
    int column = 0;
};

class Lexer {
public:
    explicit Lexer(const QString &s) : m_s(s) {}
    bool next(Token *t, QString *error)
    {
        while (m_i < m_s.size() && m_s[m_i].isSpace()) ++m_i;
        t->column = int(m_i) + 1;
        t->text.clear();
        if (m_i >= m_s.size()) { t->kind = Token::End; return true; }
        const QChar c = m_s[m_i];
        auto identAt = [&](qsizetype j) {
            qsizetype k = j;
            if (k < m_s.size() && (m_s[k].isLetter() || m_s[k] == QLatin1Char('_'))) {
                ++k;
                while (k < m_s.size() && (m_s[k].isLetterOrNumber() || m_s[k] == QLatin1Char('_'))) ++k;
            }
            return k;
        };
        if (c == QLatin1Char('$')) {
            const qsizetype k = identAt(m_i + 1);
            if (k == m_i + 1) { *error = QStringLiteral("at %1: a name after $").arg(t->column); return false; }
            t->kind = Token::Dollar;
            t->text = m_s.mid(m_i + 1, k - m_i - 1);
            m_i = k;
            return true;
        }
        if (c.isLetter() || c == QLatin1Char('_')) {
            const qsizetype k = identAt(m_i);
            t->kind = Token::Ident;
            t->text = m_s.mid(m_i, k - m_i);
            m_i = k;
            return true;
        }
        if (c.isDigit() || (c == QLatin1Char('-') && m_i + 1 < m_s.size() && m_s[m_i + 1].isDigit() && m_numberMayStart)) {
            qsizetype k = m_i + 1;
            while (k < m_s.size() && (m_s[k].isDigit() || m_s[k] == QLatin1Char('.'))) ++k;
            bool ok = false;
            t->number = m_s.mid(m_i, k - m_i).toDouble(&ok);
            if (!ok) { *error = QStringLiteral("at %1: a number").arg(t->column); return false; }
            t->kind = Token::Number;
            m_i = k;
            return true;
        }
        if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
            qsizetype k = m_i + 1;
            QString out;
            while (k < m_s.size() && m_s[k] != c) {
                if (m_s[k] == QLatin1Char('\\') && k + 1 < m_s.size()) ++k;
                out += m_s[k++];
            }
            if (k >= m_s.size()) { *error = QStringLiteral("at %1: a string that does not end").arg(t->column); return false; }
            t->kind = Token::String;
            t->text = out;
            m_i = k + 1;
            return true;
        }
        static const QStringList two{QStringLiteral("=="), QStringLiteral("!="), QStringLiteral("<="), QStringLiteral(">=")};
        if (two.contains(m_s.mid(m_i, 2))) { t->kind = Token::Op; t->text = m_s.mid(m_i, 2); m_i += 2; return true; }
        if (c == QLatin1Char('<') || c == QLatin1Char('>')) { t->kind = Token::Op; t->text = c; ++m_i; return true; }
        if (QStringLiteral(".[](),").contains(c)) { t->kind = Token::Punct; t->text = c; ++m_i; return true; }
        *error = QStringLiteral("at %1: unexpected '%2'").arg(t->column).arg(c);
        return false;
    }
    void setNumberMayStart(bool b) { m_numberMayStart = b; }

private:
    QString m_s;
    qsizetype m_i = 0;
    bool m_numberMayStart = true;
};

using NodeP = std::shared_ptr<ScreenExpr::Node>;

class Parser {
public:
    Parser(const QString &s, QString *error) : m_lex(s), m_error(error) {}
    NodeP parse()
    {
        if (!advance()) return {};
        NodeP n = orExpr();
        if (!n) return {};
        if (m_t.kind != Token::End) return fail(QStringLiteral("unexpected '%1'").arg(m_t.text));
        return n;
    }

private:
    NodeP fail(const QString &why)
    {
        if (m_error->isEmpty()) *m_error = QStringLiteral("at %1: %2").arg(m_t.column).arg(why);
        return {};
    }
    bool advance()
    {
        // A '-' starts a number only where an operand is expected (after an operator, '(', ',', '[' or at the start).
        const bool operandNext = m_t.kind == Token::End || m_t.kind == Token::Op || (m_t.kind == Token::Punct && m_t.text != QLatin1String(")") && m_t.text != QLatin1String("]"))
                                 || (m_t.kind == Token::Ident && (m_t.text == QLatin1String("and") || m_t.text == QLatin1String("or") || m_t.text == QLatin1String("not") || m_t.text == QLatin1String("in")));
        m_lex.setNumberMayStart(operandNext);
        return m_lex.next(&m_t, m_error);
    }
    bool isWord(const char *w) const { return m_t.kind == Token::Ident && m_t.text == QLatin1String(w); }
    bool isPunct(const char *p) const { return m_t.kind == Token::Punct && m_t.text == QLatin1String(p); }
    NodeP make(ScreenExpr::Node::Kind k, QList<NodeP> kids = {})
    {
        auto n = std::make_shared<ScreenExpr::Node>();
        n->kind = k;
        n->kids = std::move(kids);
        return n;
    }
    NodeP orExpr()
    {
        NodeP l = andExpr();
        while (l && isWord("or")) {
            if (!advance()) return {};
            NodeP r = andExpr();
            if (!r) return {};
            l = make(ScreenExpr::Node::Or, {l, r});
        }
        return l;
    }
    NodeP andExpr()
    {
        NodeP l = notExpr();
        while (l && isWord("and")) {
            if (!advance()) return {};
            NodeP r = notExpr();
            if (!r) return {};
            l = make(ScreenExpr::Node::And, {l, r});
        }
        return l;
    }
    NodeP notExpr()
    {
        if (isWord("not")) {
            if (!advance()) return {};
            NodeP k = notExpr();
            return k ? make(ScreenExpr::Node::Not, {k}) : NodeP();
        }
        return cmp();
    }
    NodeP cmp()
    {
        NodeP l = atom();
        if (!l) return {};
        if (m_t.kind == Token::Op) {
            const QString op = m_t.text;
            if (!advance()) return {};
            NodeP r = atom();
            if (!r) return {};
            NodeP n = make(ScreenExpr::Node::Cmp, {l, r});
            n->op = op;
            return n;
        }
        if (isWord("in")) {
            if (!advance()) return {};
            NodeP r = atom();
            if (!r) return {};
            return make(ScreenExpr::Node::In, {l, r});
        }
        return l;
    }
    bool steps(ScreenExpr::Node *n)
    {
        for (;;) {
            if (isPunct(".")) {
                if (!advance()) return false;
                if (m_t.kind != Token::Ident) { fail(QStringLiteral("a field name after '.'")); return false; }
                n->steps << QJsonValue(m_t.text);
                if (!advance()) return false;
            } else if (isPunct("[")) {
                if (!advance()) return false;
                if (m_t.kind != Token::Number || m_t.number != std::floor(m_t.number) || m_t.number < 0) { fail(QStringLiteral("an index")); return false; }
                n->steps << QJsonValue(int(m_t.number));
                if (!advance()) return false;
                if (!isPunct("]")) { fail(QStringLiteral("']'")); return false; }
                if (!advance()) return false;
            } else {
                return true;
            }
        }
    }
    NodeP atom()
    {
        if (m_t.kind == Token::Number || m_t.kind == Token::String) {
            NodeP n = make(ScreenExpr::Node::Literal);
            n->value = m_t.kind == Token::Number ? QJsonValue(m_t.number) : QJsonValue(m_t.text);
            return advance() ? n : NodeP();
        }
        if (m_t.kind == Token::Dollar) {
            NodeP n = make(ScreenExpr::Node::Ref);
            n->root = QLatin1Char('$') + m_t.text;
            if (!advance() || !steps(n.get())) return {};
            return n;
        }
        if (isPunct("(")) {
            if (!advance()) return {};
            NodeP n = orExpr();
            if (!n) return {};
            if (!isPunct(")")) return fail(QStringLiteral("')'"));
            return advance() ? n : NodeP();
        }
        if (isPunct("[")) {
            NodeP n = make(ScreenExpr::Node::List);
            if (!advance()) return {};
            if (!isPunct("]")) {
                for (;;) {
                    NodeP e = orExpr();
                    if (!e) return {};
                    n->kids << e;
                    if (isPunct(",")) { if (!advance()) return {}; continue; }
                    break;
                }
            }
            if (!isPunct("]")) return fail(QStringLiteral("']'"));
            return advance() ? n : NodeP();
        }
        if (m_t.kind == Token::Ident) {
            const QString w = m_t.text;
            if (w == QLatin1String("true") || w == QLatin1String("false") || w == QLatin1String("null")) {
                NodeP n = make(ScreenExpr::Node::Literal);
                n->value = w == QLatin1String("null") ? QJsonValue() : QJsonValue(w == QLatin1String("true"));
                return advance() ? n : NodeP();
            }
            static const QStringList roots{QStringLiteral("reads"), QStringLiteral("state"), QStringLiteral("lease"), QStringLiteral("vars"), QStringLiteral("program")};
            if (roots.contains(w)) {
                NodeP n = make(ScreenExpr::Node::Ref);
                n->root = w;
                if (!advance() || !steps(n.get())) return {};
                return n;
            }
            static const QStringList funcs{QStringLiteral("isEmpty"), QStringLiteral("count"), QStringLiteral("len"), QStringLiteral("first"), QStringLiteral("last")};
            if (funcs.contains(w)) {
                NodeP n = make(ScreenExpr::Node::Func);
                n->op = w;
                if (!advance()) return {};
                if (!isPunct("(")) return fail(QStringLiteral("'(' after %1").arg(w));
                if (!advance()) return {};
                for (;;) {
                    NodeP e = orExpr();
                    if (!e) return {};
                    n->kids << e;
                    if (isPunct(",")) { if (!advance()) return {}; continue; }
                    break;
                }
                if (!isPunct(")")) return fail(QStringLiteral("')'"));
                const int argc = int(n->kids.size());
                const bool okArgs = (w == QLatin1String("first") || w == QLatin1String("last")) ? (argc == 2 || argc == 3) : argc == 1;
                if (!okArgs) return fail(QStringLiteral("%1 takes %2").arg(w, (w == QLatin1String("first") || w == QLatin1String("last")) ? QStringLiteral("2 or 3 arguments") : QStringLiteral("1 argument")));
                return advance() ? n : NodeP();
            }
            return fail(QStringLiteral("unknown name '%1' (a $name, reads., state., lease., vars., program., true, false, null or a function)").arg(w));
        }
        if (m_t.kind == Token::End) return fail(QStringLiteral("an operand at the end"));
        return fail(QStringLiteral("unexpected '%1'").arg(m_t.text));
    }

    Lexer m_lex;
    QString *m_error;
    Token m_t;
};

QJsonValue step(const QJsonValue &v, const QJsonValue &s)
{
    if (s.isString()) return v.isObject() ? v.toObject().value(s.toString()) : QJsonValue();
    if (v.isArray()) {
        const QJsonArray a = v.toArray();
        const int i = s.toInt();
        return i >= 0 && i < a.size() ? a.at(i) : QJsonValue();
    }
    return QJsonValue();
}

QJsonValue undefinedToNull(const QJsonValue &v) { return v.isUndefined() ? QJsonValue() : v; }

bool equal(const QJsonValue &a, const QJsonValue &b)
{
    if (a.isDouble() && b.isDouble()) return a.toDouble() == b.toDouble();
    return undefinedToNull(a) == undefinedToNull(b);
}

void collect(const ScreenExpr::Node *n, QStringList *out)
{
    if (n->kind == ScreenExpr::Node::Ref) out->append(n->text());
    for (const auto &k : n->kids) collect(k.get(), out);
}

QJsonValue eval(const ScreenExpr::Node *n, const QJsonObject &env)
{
    using N = ScreenExpr::Node;
    switch (n->kind) {
    case N::Literal: return n->value;
    case N::List: {
        QJsonArray a;
        for (const auto &k : n->kids) a.append(eval(k.get(), env));
        return a;
    }
    case N::Ref: {
        QJsonValue v;
        if (n->root.startsWith(QLatin1Char('$'))) {
            const QString name = n->root.mid(1);
            const QJsonObject vars = env.value("vars").toObject(), widgets = env.value("widgets").toObject();
            v = vars.contains(name) ? vars.value(name) : widgets.contains(name) ? widgets.value(name) : env.value(name);
        } else {
            v = env.value(n->root);
        }
        for (const QJsonValue &s : n->steps) v = step(v, s);
        return undefinedToNull(v);
    }
    case N::Not: return !ScreenExpr::truthy(eval(n->kids[0].get(), env));
    case N::And: return ScreenExpr::truthy(eval(n->kids[0].get(), env)) && ScreenExpr::truthy(eval(n->kids[1].get(), env));
    case N::Or: return ScreenExpr::truthy(eval(n->kids[0].get(), env)) || ScreenExpr::truthy(eval(n->kids[1].get(), env));
    case N::In: {
        const QJsonValue x = eval(n->kids[0].get(), env), list = eval(n->kids[1].get(), env);
        for (const auto &e : list.toArray()) if (equal(x, e)) return true;
        return false;
    }
    case N::Cmp: {
        const QJsonValue a = eval(n->kids[0].get(), env), b = eval(n->kids[1].get(), env);
        if (n->op == QLatin1String("==")) return equal(a, b);
        if (n->op == QLatin1String("!=")) return !equal(a, b);
        // Ordering compares two numbers or two strings; anything else is false.
        int c = 0;
        if (a.isDouble() && b.isDouble()) c = a.toDouble() < b.toDouble() ? -1 : a.toDouble() > b.toDouble() ? 1 : 0;
        else if (a.isString() && b.isString()) c = QString::compare(a.toString(), b.toString());
        else return false;
        if (n->op == QLatin1String("<")) return c < 0;
        if (n->op == QLatin1String(">")) return c > 0;
        if (n->op == QLatin1String("<=")) return c <= 0;
        return c >= 0;
    }
    case N::Func: {
        const QJsonValue x = eval(n->kids[0].get(), env);
        if (n->op == QLatin1String("isEmpty"))
            return x.isNull() || x.isUndefined() || (x.isString() && x.toString().isEmpty()) || (x.isArray() && x.toArray().isEmpty())
                   || (x.isObject() && x.toObject().isEmpty());
        if (n->op == QLatin1String("count") || n->op == QLatin1String("len"))
            return x.isArray() ? double(x.toArray().size()) : x.isString() ? double(x.toString().size()) : x.isObject() ? double(x.toObject().size()) : 0.0;
        // first(value, list[, key]) / last(...): whether the value is the list's first or last item (or that item's key).
        const QJsonArray list = eval(n->kids[1].get(), env).toArray();
        if (list.isEmpty()) return false;
        QJsonValue item = n->op == QLatin1String("first") ? list.first() : list.last();
        if (n->kids.size() == 3) item = item.toObject().value(eval(n->kids[2].get(), env).toString());
        return equal(x, item);
    }
    }
    return QJsonValue();
}

} // namespace

ScreenExpr::ScreenExpr() = default;
ScreenExpr::~ScreenExpr() = default;
ScreenExpr::ScreenExpr(ScreenExpr &&) noexcept = default;
ScreenExpr &ScreenExpr::operator=(ScreenExpr &&) noexcept = default;

bool ScreenExpr::parse(const QString &text, QString *error)
{
    QString e;
    Parser p(text, &e);
    m_root = p.parse();
    if (!m_root && error) *error = e.isEmpty() ? QStringLiteral("cannot parse") : e;
    return m_root != nullptr;
}

QStringList ScreenExpr::references() const
{
    QStringList out;
    if (m_root) collect(m_root.get(), &out);
    return out;
}

QJsonValue ScreenExpr::evaluate(const QJsonValue &env) const
{
    return m_root ? eval(m_root.get(), env.toObject()) : QJsonValue();
}

bool ScreenExpr::truthy(const QJsonValue &v)
{
    if (v.isBool()) return v.toBool();
    if (v.isDouble()) return v.toDouble() != 0;
    if (v.isString()) return !v.toString().isEmpty();
    if (v.isArray()) return !v.toArray().isEmpty();
    if (v.isObject()) return true;
    return false;
}

}
