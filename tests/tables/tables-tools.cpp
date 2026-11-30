// Test tools program for app tables (tst_tables): task "scan" lists the folders the service read from the
// folders table and writes dirs, series and files rows through tables.jsonl; task "missing" never runs.
#include "nucleo/tools/TaskContext.h"
#include "nucleo/tools/ToolsProgram.h"

#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QThread>

using namespace nucleo;
using namespace nucleo::tools;

namespace {
QString iso(const QDateTime &t) { return t.toUTC().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss.zzzZ")); }
}

class ScanTask : public Task {
public:
    explicit ScanTask(QString name = QStringLiteral("scan")) : m_name(std::move(name)) {}
    QString name() const override { return m_name; }
    QString m_name;
    int run(TaskContext &ctx) override
    {
        const QString mode = ctx.paramString("mode");
        const QString scanTime = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ"));
        QJsonArray seenInputs;
        QString error;
        const bool ok = ctx.readTableInput(QStringLiteral("folders"), [&](const QJsonObject &folder) {
            seenInputs.append(folder);
            const qint64 id = folder.value("id").toInteger();
            const QString path = folder.value("path").toString();
            ctx.tableUpdate(QStringLiteral("folders"), {{"scan_state", "running"}, {"scan_started_at", scanTime}}, {{"id", id}});
            ctx.tableCommit();
            const QJsonObject dirKey{{"path", path}, {"member_path", ""}};
            const QFileInfoList files = QDir(path).entryInfoList(QDir::Files, QDir::Name);
            ctx.tableUpsert(QStringLiteral("dirs"), {{"folder_id", id}, {"path", path}, {"member_path", ""}, {"parent_id", QJsonValue()},
                                                     {"n_files", files.size()}, {"first_seen_at", scanTime}, {"last_seen_at", scanTime}});
            const QJsonObject dir = TaskContext::ref(QStringLiteral("dirs"), dirKey);
            const QJsonObject seriesKey{{"dir_id", dir}, {"prefix", "img"}, {"run", QJsonValue()}, {"format", "cbf"}};
            ctx.tableUpsert(QStringLiteral("series"), QJsonObject{{"dir_id", dir}, {"prefix", "img"}, {"run", QJsonValue()}, {"format", "cbf"},
                                                                  {"image_count", files.size()}});
            const QJsonObject series = TaskContext::ref(QStringLiteral("series"), seriesKey);
            QJsonArray names;
            for (const QFileInfo &f : files) {
                names.append(f.fileName());
                ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", f.fileName()}, {"size", f.size()},
                                                          {"mtime", iso(f.lastModified())}, {"series_id", series}, {"meta", QJsonObject{{"n", 1}}},
                                                          {"first_seen_at", scanTime}, {"last_seen_at", scanTime}, {"gone_at", QJsonValue()}});
            }
            ctx.tableUpdate(QStringLiteral("files"), {{"gone_at", scanTime}},
                            {{"dir_id", dir}, {"gone_at", QJsonValue()}, {"name", QJsonObject{{"not_in", names}}}});
            if (mode == QLatin1String("bad_column"))
                ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", "bad"}, {"nosuch", 1}});
            if (mode == QLatin1String("fresh_read")) {
                // A fresh read, and the files of this folder's directory through a sub-select.
                int folders = 0, files = 0;
                QString e1, e2, e3;
                const bool r1 = ctx.readTableNow(QStringLiteral("folders"), {QStringLiteral("id"), QStringLiteral("path")}, {{"enabled", 1}},
                                                 [&](const QJsonObject &) { ++folders; return true; }, &e1);
                const bool r2 = ctx.readTableNow(QStringLiteral("files"), {QStringLiteral("name")},
                                                 {{"dir_id", QJsonObject{{"in_table", QJsonObject{{"table", "dirs"}, {"column", "id"},
                                                                                                   {"where", QJsonObject{{"path", path}}}}}}}},
                                                 [&](const QJsonObject &) { ++files; return true; }, &e2);
                const bool r3 = ctx.readTableNow(QStringLiteral("nowhere"), {QStringLiteral("x")}, {}, [](const QJsonObject &) { return true; }, &e3);
                ctx.setResult(QStringLiteral("fresh"), QJsonObject{{"ok1", r1}, {"folders", folders}, {"ok2", r2}, {"files", files},
                                                                   {"ok3", r3}, {"error3", e3}, {"e1", e1}, {"e2", e2}});
            }
            if (mode == QLatin1String("wait_cancel")) {
                // A committed row, then wait to be cancelled: that row must be in the table before the job says cancelled.
                ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", QStringLiteral("cancel-marker-%1").arg(ctx.runId())}});
                ctx.tableCommit();
                for (int i = 0; i < 300 && !TaskContext::isCancelRequested(); ++i) QThread::msleep(100);
                return false;
            }
            if (mode == QLatin1String("slow")) {
                ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", "slow-marker"}});
                ctx.tableCommit();
                QThread::sleep(8);
            }
            ctx.tableUpdate(QStringLiteral("folders"), {{"scan_state", "done"}, {"scan_finished_at", TaskContext::now()}}, {{"id", id}});
            ctx.tableCommit();
            if (mode == QLatin1String("fail_tail"))
                ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", "tail-only.cbf"}});
            return true;
        }, &error);
        if (!ok) { ctx.log().error(error); return 1; }
        ctx.setResult(QStringLiteral("inputs"), seenInputs);
        return mode == QLatin1String("fail_tail") ? 1 : 0;
    }
};

class MissingTask : public Task {
public:
    QString name() const override { return QStringLiteral("missing"); }
    int run(TaskContext &) override { return 0; }
};

int main(int argc, char **argv)
{
    ToolsProgram program(QStringLiteral("tabletest"), QStringLiteral("1.0"));
    // Quick requests with table reads (quick_table_inputs) and table writes (applied by the service).
    program.addQuick(QStringLiteral("rows"), [](const QuickContext &, const QJsonObject &args, QJsonObject *out, QString *) {
        *out = {{"mine", QuickContext::tableInput(args, "mine")}, {"filtered", QuickContext::tableInput(args, "filtered")},
                {"one", QuickContext::tableInput(args, "one")}, {"forged", QuickContext::tableInput(args, "forged")}};
        return true;
    });
    program.addQuick(QStringLiteral("svc"), [](const QuickContext &, const QJsonObject &args, QJsonObject *out, QString *) {
        *out = {{"projects", QuickContext::tableInput(args, "projects")}, {"f", QuickContext::tableInput(args, "f")}};
        return true;
    });
    for (const char *n : {"svcbroken", "svcmissing"})
        program.addQuick(QString::fromLatin1(n), [](const QuickContext &, const QJsonObject &, QJsonObject *out, QString *) {
            *out = {{"ran", true}};
            return true;
        });
    program.addQuick(QStringLiteral("broken"), [](const QuickContext &, const QJsonObject &, QJsonObject *out, QString *) {
        *out = {{"ran", true}};
        return true;
    });
    program.addQuick(QStringLiteral("write"), [](const QuickContext &ctx, const QJsonObject &args, QJsonObject *out, QString *) {
        const QJsonObject dir = TaskContext::ref(QStringLiteral("dirs"), {{"path", args.value("path")}, {"member_path", ""}});
        ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", QJsonObject{{"$user", true}}}, {"size", 1}});
        if (args.value("bad").toBool()) ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", "x"}, {"nosuch", 1}});
        if (args.value("tag").isString()) // a user column: only {"$user": true} or null
            ctx.tableUpsert(QStringLiteral("files"), {{"dir_id", dir}, {"name", "tagged"}, {"tag", args.value("tag").toString() == "$user"
                                                                                                    ? QJsonValue(QJsonObject{{"$user", true}}) : args.value("tag")}});
        *out = {{"queued", true}};
        return true;
    });
    program.addTask([] { return std::make_unique<ScanTask>(); });
    program.addTask([] { return std::make_unique<MissingTask>(); });
    return program.exec(argc, argv);
}
