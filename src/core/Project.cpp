#include "nucleo/core/Project.h"

namespace nucleo {

QJsonObject Project::toJson() const
{
    return {{"schema", kSchema}, {"app", app}, {"user", user}, {"folder", folder}, {"name", name},
            {"number", number}, {"created", created}, {"updated", updated}, {"archived", archived},
            {"next_job", nextJob}, {"info", info}, {"origin", origin.isEmpty() ? QJsonValue() : QJsonValue(origin)}};
}

bool Project::fromJson(const QJsonObject &o, Project *out, QString *error)
{
    if (o.value("schema").toInt() != kSchema) {
        if (error) *error = QStringLiteral("project.json schema %1 is not %2").arg(o.value("schema").toInt()).arg(kSchema);
        return false;
    }
    Project p;
    p.app = o.value("app").toString();
    p.user = o.value("user").toString();
    p.folder = o.value("folder").toString();
    p.name = o.value("name").toString();
    p.number = o.value("number").toInt();
    p.created = o.value("created").toString();
    p.updated = o.value("updated").toString();
    p.archived = o.value("archived").toBool();
    p.nextJob = o.value("next_job").toInt(1);
    p.info = o.value("info").toObject();
    p.origin = o.value("origin").toObject();
    if (p.folder.isEmpty() || p.app.isEmpty() || p.user.isEmpty() || p.number < 1) {
        if (error) *error = QStringLiteral("project.json lacks app, user, folder or number");
        return false;
    }
    *out = p;
    return true;
}

}
