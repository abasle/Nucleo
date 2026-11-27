// nucleo-run --job-dir <dir> -- <program> [args...]
// Runs the program, writes its stdout/stderr line by line, each line time-stamped,
// into <dir>/stdout.log and <dir>/stderr.log, and its exit code into <dir>/exit_code
// (design §6.4). Same wrapper for local and SLURM jobs. Exits with the program's code.
#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Paths.h"
#include "nucleo/core/Time.h"

#include <QCoreApplication>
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

    p.start(program, args);
    app.exec();
    return code < 0 ? 137 : code;
}
