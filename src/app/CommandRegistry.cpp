#include "nucleo/app/CommandRegistry.h"

#include <cmath>

namespace nucleo::app {

namespace {
QString range(const ArgSpec &a)
{
    if (!a.choices.isEmpty()) return a.choices.join(QLatin1Char('|'));
    if (a.min && a.max) return QStringLiteral("%1..%2").arg(*a.min).arg(*a.max);
    if (a.min) return QStringLiteral(">= %1").arg(*a.min);
    if (a.max) return QStringLiteral("<= %1").arg(*a.max);
    return {};
}
QJsonObject describe(const CommandSpec &s)
{
    QJsonArray args;
    for (const ArgSpec &a : s.args) {
        QJsonObject o{{"name", a.name}, {"type", a.type}, {"required", a.required}};
        const QString r = range(a);
        if (!r.isEmpty()) o.insert("range", r);
        if (!a.description.isEmpty()) o.insert("description", a.description);
        args.append(o);
    }
    return {{"name", s.name}, {"description", s.description}, {"control", s.control}, {"remote", s.remote}, {"args", args}};
}
bool checkArg(const ArgSpec &a, const QJsonValue &v, QString *error)
{
    auto fail = [&](const QString &why) { *error = QStringLiteral("%1: %2").arg(a.name, why); return false; };
    if (a.type == QLatin1String("int") || a.type == QLatin1String("number")) {
        if (!v.isDouble() || !std::isfinite(v.toDouble())) return fail(QStringLiteral("a number is required"));
        const double d = v.toDouble();
        if (a.type == QLatin1String("int") && std::floor(d) != d) return fail(QStringLiteral("an integer is required"));
        if ((a.min && d < *a.min) || (a.max && d > *a.max)) return fail(QStringLiteral("out of range (%1)").arg(range(a)));
        return true;
    }
    if (a.type == QLatin1String("bool")) return v.isBool() || fail(QStringLiteral("true or false is required"));
    if (a.type == QLatin1String("string")) {
        if (!v.isString()) return fail(QStringLiteral("a string is required"));
        if (v.toString().size() > a.maxLength) return fail(QStringLiteral("at most %1 characters").arg(a.maxLength));
        if (!a.choices.isEmpty() && !a.choices.contains(v.toString())) return fail(QStringLiteral("one of %1").arg(a.choices.join(QStringLiteral(", "))));
        return true;
    }
    if (a.type == QLatin1String("object")) return v.isObject() || fail(QStringLiteral("a JSON object is required"));
    if (a.type == QLatin1String("array")) return v.isArray() || fail(QStringLiteral("a JSON array is required"));
    return fail(QStringLiteral("unknown argument type %1").arg(a.type));
}
}

void CommandRegistry::add(const CommandSpec &spec, CommandHandler handler)
{
    for (Entry &e : m_entries)
        if (e.spec.name == spec.name) { e = Entry{spec, std::move(handler)}; return; }
    m_entries << Entry{spec, std::move(handler)};
}

const CommandSpec *CommandRegistry::find(const QString &name) const
{
    for (const Entry &e : m_entries)
        if (e.spec.name == name) return &e.spec;
    return nullptr;
}

QStringList CommandRegistry::names() const
{
    QStringList n;
    for (const Entry &e : m_entries) n << e.spec.name;
    return n;
}

bool CommandRegistry::validate(const QString &name, const QJsonObject &args, const CallContext &ctx, QString *error) const
{
    const CommandSpec *s = find(name);
    if (!s) { *error = QStringLiteral("unknown command %1").arg(name); return false; }
    if (ctx.source == Source::Remote) {
        if (!s->remote) { *error = QStringLiteral("%1 is not offered remotely").arg(name); return false; }
        if (s->control && m_remoteControl && !m_remoteControl()) { *error = QStringLiteral("remote control is not allowed now"); return false; }
    }
    for (auto it = args.begin(); it != args.end(); ++it) {
        bool known = false;
        for (const ArgSpec &a : s->args) known = known || a.name == it.key();
        if (!known) { *error = QStringLiteral("unknown argument %1").arg(it.key()); return false; }
    }
    for (const ArgSpec &a : s->args) {
        if (!args.contains(a.name)) {
            if (a.required) { *error = QStringLiteral("%1: required").arg(a.name); return false; }
            continue;
        }
        if (!checkArg(a, args.value(a.name), error)) return false;
    }
    return true;
}

void CommandRegistry::execute(const QString &name, const QJsonObject &args, const CallContext &ctx, const Reply &reply) const
{
    QString error;
    if (!validate(name, args, ctx, &error)) { reply(false, {}, error); return; }
    for (const Entry &e : m_entries)
        if (e.spec.name == name) { e.handler(args, ctx, reply); return; }
}

QJsonArray CommandRegistry::published() const
{
    QJsonArray out;
    for (const Entry &e : m_entries)
        if (e.spec.remote) {
            QJsonObject d = describe(e.spec);
            d.remove("remote");
            out.append(d);
        }
    return out;
}

QJsonArray CommandRegistry::all() const
{
    QJsonArray out;
    for (const Entry &e : m_entries) out.append(describe(e.spec));
    return out;
}

}
