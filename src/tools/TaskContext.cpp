#include "nucleo/tools/TaskContext.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"

#include <QDir>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QProcess>
#include <QThread>
#include <atomic>
#include <cstdio>

namespace nucleo::tools {

std::atomic<bool> gCancelRequested{false};

QList<ParamError> Task::validate(const QJsonObject &, const QList<InputJob> &) const { return {}; }

TaskContext::TaskContext(QString jobDir, QString runId, QJsonObject params, QList<InputJob> inputs)
    : m_jobDir(std::move(jobDir)), m_runId(std::move(runId)), m_params(std::move(params)),
      m_inputs(std::move(inputs)),
      m_debug(m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kDebugLog)),
      m_log(m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTaskLog), &m_debug)
{
}

const InputJob *TaskContext::input(const QString &job) const
{
    for (const auto &i : m_inputs)
        if (i.job == job)
            return &i;
    return nullptr;
}

QStringList TaskContext::paramList(const QString &id) const
{
    QStringList out;
    for (const auto &v : m_params.value(id).toArray()) out << v.toString();
    return out;
}

QString TaskContext::userAppDir()
{
    return QDir::homePath() + QStringLiteral("/.config/nucleo/") + qEnvironmentVariable("NUCLEO_APP");
}

QString TaskContext::appConfigPath() const { return qEnvironmentVariable("NUCLEO_APP_CONFIG"); }

QJsonObject TaskContext::appConfig()
{
    QJsonObject o;
    if (!appConfigPath().isEmpty() && !readJsonObject(appConfigPath(), &o, nullptr))
        m_log.warning(QStringLiteral("app configuration %1 cannot be read").arg(appConfigPath()));
    return o;
}

void TaskContext::tableLine(const QJsonObject &line)
{
    if (!m_tables) {
        m_tables = std::make_unique<QFile>(m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTables));
        if (!m_tables->open(QIODevice::WriteOnly | QIODevice::Append))
            m_log.error(QStringLiteral("cannot write %1: %2").arg(m_tables->fileName(), m_tables->errorString()));
    }
    if (m_tables->isOpen()) m_tables->write(QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n');
}

void TaskContext::trainingWrite(const QJsonObject &write)
{
    if (!m_training) {
        m_training = std::make_unique<QFile>(m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTraining));
        if (!m_training->open(QIODevice::WriteOnly | QIODevice::Append))
            m_log.error(QStringLiteral("cannot write %1: %2").arg(m_training->fileName(), m_training->errorString()));
    }
    if (!m_training->isOpen()) return;
    m_training->write(QJsonDocument(write).toJson(QJsonDocument::Compact) + '\n');
    m_training->flush();
}

void TaskContext::aiExample(const QJsonObject &example)
{
    if (!m_examples) {
        m_examples = std::make_unique<QFile>(m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kAiExamples));
        if (!m_examples->open(QIODevice::WriteOnly | QIODevice::Append))
            m_log.error(QStringLiteral("cannot write %1: %2").arg(m_examples->fileName(), m_examples->errorString()));
    }
    if (!m_examples->isOpen()) return;
    m_examples->write(QJsonDocument(example).toJson(QJsonDocument::Compact) + '\n');
    m_examples->flush();
}

void TaskContext::tableUpsert(const QString &table, const QJsonObject &row)
{
    tableLine({{"op", "upsert"}, {"table", table}, {"row", row}});
}

void TaskContext::tableUpdate(const QString &table, const QJsonObject &set, const QJsonObject &where)
{
    tableLine({{"op", "update"}, {"table", table}, {"set", set}, {"where", where}});
}

void TaskContext::tableCommit()
{
    if (!m_tables || !m_tables->isOpen()) return;
    // Exactly this line: the service finds commit points without parsing every line.
    m_tables->write("{\"op\":\"commit\"}\n");
    m_tables->flush();
}

void TaskContext::closeTables()
{
    if (m_tables && m_tables->isOpen()) m_tables->flush();
    m_tables.reset();
}

bool TaskContext::readTableNow(const QString &table, const QStringList &columns, const QJsonObject &where,
                               const std::function<bool(const QJsonObject &)> &f, QString *error, int timeoutS)
{
    const int n = ++m_tableRequests;
    const QString request = m_jobDir + QStringLiteral("/table_request_%1.json").arg(n);
    const QString reply = m_jobDir + QStringLiteral("/table_reply_%1").arg(n);
    QFile::remove(reply + QStringLiteral(".json"));
    QFile::remove(reply + QStringLiteral(".jsonl"));
    QString e;
    if (!writeJsonAtomic(request, {{"table", table}, {"columns", QJsonArray::fromStringList(columns)}, {"where", where},
                                   {"run_id", m_runId}, {"time", isoNow()}}, &e)) {
        if (error) *error = e;
        return false;
    }
    QElapsedTimer t;
    t.start();
    QJsonObject status;
    while (!readJsonObject(reply + QStringLiteral(".json"), &status, nullptr)) {
        if (isCancelRequested() || t.elapsed() > qint64(timeoutS) * 1000) {
            if (error) *error = isCancelRequested() ? QStringLiteral("cancelled") : QStringLiteral("read of %1: no answer within %2 s").arg(table).arg(timeoutS);
            QFile::remove(request);
            return false;
        }
        QThread::msleep(100);
    }
    bool ok = status.value("ok").toBool();
    if (!ok) {
        if (error) *error = QStringLiteral("read of %1: %2").arg(table, status.value("error").toString());
    } else {
        QFile in(reply + QStringLiteral(".jsonl"));
        ok = in.open(QIODevice::ReadOnly);
        if (!ok && error) *error = QStringLiteral("read of %1: %2").arg(table, in.errorString());
        while (ok && !in.atEnd()) {
            const QByteArray line = in.readLine();
            if (line.trimmed().isEmpty()) continue;
            const QJsonDocument d = QJsonDocument::fromJson(line);
            if (!d.isObject()) { ok = false; if (error) *error = QStringLiteral("read of %1: a line is not a JSON object").arg(table); break; }
            if (!f(d.object())) break;
        }
    }
    m_debug.d(QStringLiteral("readTableNow %1 #%2: %3 in %4 ms").arg(table).arg(n).arg(ok ? QStringLiteral("ok") : QStringLiteral("failed")).arg(t.elapsed()));
    // Done with: the folder does not fill up with one file pair per read.
    QFile::remove(request);
    QFile::remove(reply + QStringLiteral(".json"));
    QFile::remove(reply + QStringLiteral(".jsonl"));
    return ok;
}

QString TaskContext::tableInputPath(const QString &table) const
{
    return m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kTableInputPrefix) + table + QStringLiteral(".jsonl");
}

bool TaskContext::readTableInput(const QString &table, const std::function<bool(const QJsonObject &)> &f, QString *error) const
{
    QFile in(tableInputPath(table));
    if (!in.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("%1: %2 (is %3 in the task's table_inputs?)").arg(in.fileName(), in.errorString(), table);
        return false;
    }
    while (!in.atEnd()) {
        const QByteArray line = in.readLine();
        if (line.trimmed().isEmpty()) continue;
        QJsonParseError pe;
        const QJsonDocument d = QJsonDocument::fromJson(line, &pe);
        if (pe.error != QJsonParseError::NoError || !d.isObject()) {
            if (error) *error = QStringLiteral("%1: a line is not a JSON object").arg(in.fileName());
            return false;
        }
        if (!f(d.object())) break;
    }
    return true;
}

bool TaskContext::isCancelRequested() { return gCancelRequested.load(); }

void TaskContext::progress(double fraction, const QString &message)
{
    writeJsonAtomic(m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kProgress),
                    {{"fraction", fraction}, {"message", message}, {"time", isoNow()}}, nullptr);
}

void TaskContext::phase(const QString &name)
{
    endPhases();
    m_phaseName = name;
    m_phaseStart = isoNow();
    m_debug.d(QStringLiteral("phase: %1").arg(name));
}

void TaskContext::endPhases()
{
    if (m_phaseName.isEmpty())
        return;
    m_phases.append(QJsonObject{{"name", m_phaseName}, {"start", m_phaseStart}, {"end", isoNow()}});
    m_phaseName.clear();
}

void TaskContext::live(const QString &type, const QJsonObject &data)
{
    appendJsonLine(m_jobDir + QLatin1Char('/') + QLatin1String(jobfile::kLive),
                   {{"time", isoNow()}, {"type", type}, {"data", data}}, nullptr);
}

int TaskContext::runCommand(const QString &program, const QStringList &args)
{
    m_debug.d(QStringLiteral("run: %1 %2").arg(program, args.join(QLatin1Char(' '))));
    QProcess p;
    p.setWorkingDirectory(m_jobDir);
    p.start(program, args);
    if (!p.waitForStarted(10000)) {
        m_log.error(QStringLiteral("cannot start %1: %2").arg(program, p.errorString()));
        return -1;
    }
    auto forward = [&p] {
        const QByteArray out = p.readAllStandardOutput();
        if (!out.isEmpty()) { std::fwrite(out.constData(), 1, size_t(out.size()), stdout); std::fflush(stdout); }
        const QByteArray err = p.readAllStandardError();
        if (!err.isEmpty()) { std::fwrite(err.constData(), 1, size_t(err.size()), stderr); std::fflush(stderr); }
    };
    while (!p.waitForFinished(200)) {
        forward();
        if (isCancelRequested()) {
            p.terminate();
            if (!p.waitForFinished(10000))
                p.kill();
            p.waitForFinished(2000);
            forward();
            m_log.warning(QStringLiteral("%1 stopped: cancel requested").arg(program));
            return -1;
        }
    }
    forward();
    const int code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    m_debug.d(QStringLiteral("exit %1: %2").arg(code).arg(program));
    return code;
}

void TaskContext::addOutputFile(const QString &path, const QString &kind)
{
    m_files.append(QJsonObject{{"path", path}, {"kind", kind}});
}

void TaskContext::setResult(const QString &key, const QJsonValue &value) { m_results.insert(key, value); }

QJsonObject TaskContext::outputsJson(int exitCode) const
{
    return {{"schema", 1}, {"run_id", m_runId}, {"exit_code", exitCode}, {"files", m_files},
            {"results", m_results}, {"phases", m_phases}};
}

}
