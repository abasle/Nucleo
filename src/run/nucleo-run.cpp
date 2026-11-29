// nucleo-run --job-dir <dir> -- <program> [args...]
// Runs the program, writes its stdout/stderr line by line, each line time-stamped,
// into <dir>/stdout.log and <dir>/stderr.log, and its exit code into <dir>/exit_code
// (design §6.4). Same wrapper for local and SLURM jobs. Exits with the program's code.
// Every 5 s, and at the end, it also writes <dir>/io.json: the bytes read and written by the program and everything it
// started (from /proc/<pid>/io, readable here because the wrapper runs as the job's user), and the rates
// over the last interval.
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTextStream>
#include <QTimer>
#include <atomic>
#include <csignal>

using namespace nucleo;

namespace {
std::atomic<bool> gTerm{false};
void onTerm(int) { gTerm.store(true); }

// Splits a channel into lines and appends them, time-stamped, to one file.
class LineSink {
public:
    explicit LineSink(const QString &path) : m_file(path)
    {
        if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append))
            QTextStream(stderr) << "nucleo-run: cannot open " << path << ": " << m_file.errorString() << '\n';
    }
    void add(const QByteArray &bytes)
    {
        m_pending += bytes;
        qsizetype nl;
        while ((nl = m_pending.indexOf('\n')) >= 0) {
            write(m_pending.left(nl));
            m_pending.remove(0, nl + 1);
        }
    }
    void finish()
    {
        if (!m_pending.isEmpty())
            write(m_pending);
        m_pending.clear();
        m_file.flush();
    }
private:
    void write(const QByteArray &line)
    {
        m_file.write(displayStampNow().toUtf8() + ' ' + line + '\n');
        m_file.flush();
    }
    QFile m_file;
    QByteArray m_pending;
};
// I/O of a process tree, summed over its life: a process that ended keeps the last values seen.
class IoSampler {
public:
    struct Io { qint64 rchar = 0, wchar = 0, readBytes = 0, writeBytes = 0; };
    void sample(qint64 root)
    {
        // Parent of every process (field 4 of /proc/<pid>/stat), to find root's descendants.
        QHash<qint64, qint64> parent;
        for (const QString &d : QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            bool ok = false;
            const qint64 pid = d.toLongLong(&ok);
            if (!ok) continue;
            QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QByteArray stat = f.readAll();
            const qsizetype close = stat.lastIndexOf(')');
            const QList<QByteArray> fields = stat.mid(close + 2).split(' ');
            if (fields.size() > 1) parent.insert(pid, fields.at(1).toLongLong());
        }
        for (auto it = parent.cbegin(); it != parent.cend(); ++it) {
            qint64 p = it.key();
            for (int depth = 0; p > 1 && p != root && depth < 64; ++depth) p = parent.value(p, 0);
            if (p != root) continue;
            QFile f(QStringLiteral("/proc/%1/io").arg(it.key()));
            if (!f.open(QIODevice::ReadOnly)) continue;
            Io io;
            for (const QByteArray &line : f.readAll().split('\n')) {
                const QList<QByteArray> kv = line.split(':');
                if (kv.size() != 2) continue;
                const qint64 v = kv.at(1).trimmed().toLongLong();
                if (kv.at(0) == "rchar") io.rchar = v;
                else if (kv.at(0) == "wchar") io.wchar = v;
                else if (kv.at(0) == "read_bytes") io.readBytes = v;
                else if (kv.at(0) == "write_bytes") io.writeBytes = v;
            }
            m_last.insert(it.key(), io);
        }
    }
    Io total() const
    {
        Io t;
        for (const Io &io : m_last) { t.rchar += io.rchar; t.wchar += io.wchar; t.readBytes += io.readBytes; t.writeBytes += io.writeBytes; }
        return t;
    }
private:
    QHash<qint64, Io> m_last;
};
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    const qsizetype dirIdx = a.indexOf(QStringLiteral("--job-dir"));
    const qsizetype sep = a.indexOf(QStringLiteral("--"));
    if (dirIdx < 0 || dirIdx + 1 >= a.size() || sep < 0 || sep + 1 >= a.size()) {
        QTextStream(stderr) << "usage: nucleo-run --job-dir <dir> -- <program> [args...]\n";
        return 3;
    }
    const QString jobDir = QDir(a.at(dirIdx + 1)).absolutePath();
    // A program given with a path is taken from the caller's folder, not the job folder.
    const QString given = a.at(sep + 1);
    const QString program = given.contains(QLatin1Char('/')) ? QFileInfo(given).absoluteFilePath() : given;
    const QStringList args = a.mid(sep + 2);
    auto path = [&](const char *name) { return jobDir + QLatin1Char('/') + QLatin1String(name); };
    QFile::remove(path(jobfile::kExitCode));

    std::signal(SIGTERM, onTerm);
    LineSink out(path(jobfile::kStdout)), err(path(jobfile::kStderr));
    QProcess p;
    p.setWorkingDirectory(jobDir);
    QObject::connect(&p, &QProcess::readyReadStandardOutput, [&] { out.add(p.readAllStandardOutput()); });
    QObject::connect(&p, &QProcess::readyReadStandardError, [&] { err.add(p.readAllStandardError()); });

    int code = 3;
    QObject::connect(&p, &QProcess::finished, [&](int exitCode, QProcess::ExitStatus status) {
        out.add(p.readAllStandardOutput());
        err.add(p.readAllStandardError());
        out.finish();
        err.finish();
        // -1: the program was killed by a signal.
        code = status == QProcess::NormalExit ? exitCode : -1;
        appendText(path(jobfile::kExitCode), QString::number(code) + QLatin1Char('\n'), nullptr);
        app.exit(0);
    });
    QObject::connect(&p, &QProcess::errorOccurred, [&](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        err.add(QStringLiteral("nucleo-run: cannot start %1: %2\n").arg(program, p.errorString()).toUtf8());
        err.finish();
        appendText(path(jobfile::kExitCode), QStringLiteral("127\n"), nullptr);
        code = 127;
        app.exit(0);
    });
    // Forward a SIGTERM sent to this wrapper alone; keep reading until the program ends.
    QTimer term;
    QObject::connect(&term, &QTimer::timeout, [&] {
        if (gTerm.exchange(false) && p.state() != QProcess::NotRunning)
            p.terminate();
    });
    term.start(200);

    // io.json: totals since the start and the rates over the last interval.
    IoSampler io;
    IoSampler::Io before;
    qint64 beforeMs = QDateTime::currentMSecsSinceEpoch(), peakRead = 0, peakWrite = 0;
    auto writeIo = [&] {
        const IoSampler::Io t = io.total();
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const double s = std::max<qint64>(1, now - beforeMs) / 1000.0;
        const qint64 readRate = qint64((t.rchar - before.rchar) / s), writeRate = qint64((t.wchar - before.wchar) / s);
        peakRead = std::max(peakRead, readRate);
        peakWrite = std::max(peakWrite, writeRate);
        writeJsonAtomic(path(jobfile::kIo), {{"time", isoNow()}, {"read_bytes", double(t.rchar)}, {"write_bytes", double(t.wchar)},
                                         {"storage_read_bytes", double(t.readBytes)}, {"storage_write_bytes", double(t.writeBytes)},
                                         {"read_rate_bps", double(readRate)}, {"write_rate_bps", double(writeRate)},
                                         {"peak_read_rate_bps", double(peakRead)}, {"peak_write_rate_bps", double(peakWrite)},
                                         {"interval_s", s}}, nullptr);
        before = t;
        beforeMs = now;
    };
    // Sampled every second (a process that ends between samples keeps its last values), written every 5 s
    // and when the program ends.
    QTimer ioTimer;
    int ticks = 0;
    QObject::connect(&ioTimer, &QTimer::timeout, [&] {
        if (p.processId() > 0) io.sample(p.processId());
        if (++ticks % 5 == 0) writeIo();
    });
    ioTimer.start(1000);
    QObject::connect(&p, &QProcess::finished, [&] { ioTimer.stop(); writeIo(); });

    p.start(program, args);
    app.exec();
    return code < 0 ? 137 : code;
}
