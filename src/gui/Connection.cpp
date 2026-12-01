#include "nucleo/gui/Connection.h"
#include "nucleo/gui/NucleoClient.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <csignal>
#include <sys/prctl.h>

namespace nucleo::gui {

namespace {
QString value(const QStringList &a, const QString &name)
{
    const qsizetype i = a.indexOf(name);
    return i >= 0 && i + 1 < a.size() ? a.at(i + 1) : QString();
}
}

ConnectionOptions ConnectionOptions::fromArguments(const QStringList &a)
{
    ConnectionOptions o;
    const QString server = value(a, QStringLiteral("--server"));
    o.server = QUrl(server.isEmpty() ? QSettings(QStringLiteral("NUSBF"), QStringLiteral("Nucleo")).value(QStringLiteral("server"), QStringLiteral("http://nusbf:8740")).toString()
                                     : server);
    o.local = a.contains(QStringLiteral("--local"));
    const QString base = QDir::homePath() + QStringLiteral("/nucleo-local");
    o.storage = value(a, QStringLiteral("--storage"));
    if (o.storage.isEmpty()) o.storage = base + QStringLiteral("/storage");
    o.apps = value(a, QStringLiteral("--apps"));
    if (o.apps.isEmpty()) o.apps = base + QStringLiteral("/apps");
    o.nucleo = value(a, QStringLiteral("--nucleo"));
    if (o.nucleo.isEmpty()) o.nucleo = QStringLiteral(NUCLEO_INSTALLED_NUCLEO);
    o.tableTargets = value(a, QStringLiteral("--table-targets"));
    o.trainingRoot = value(a, QStringLiteral("--training-root"));
    return o;
}

QString ConnectionOptions::usage()
{
    return QStringLiteral("  --server <url>       Nucleo service (default http://nusbf:8740)\n"
                          "  --local              start a Nucleo on this workstation as you\n"
                          "  --storage <dir>      local: storage root (default ~/nucleo-local/storage)\n"
                          "  --apps <dir>         local: registration files (default ~/nucleo-local/apps)\n"
                          "  --nucleo <program>   local: the nucleo program (default the installed one)\n"
                          "  --table-targets <file>  local: app-table targets (your own database and login)\n"
                          "  --training-root <dir>   local: an AI training-data store (outside the storage root)\n");
}

Connection::Connection(ConnectionOptions options, QString app, QObject *parent)
    : QObject(parent), m_options(std::move(options)), m_app(std::move(app))
{
    // Options filled by hand: what is left empty gets the same default as fromArguments() gives.
    const ConnectionOptions d = ConnectionOptions::fromArguments({});
    if (m_options.server.isEmpty()) m_options.server = d.server;
    if (m_options.storage.isEmpty()) m_options.storage = d.storage;
    if (m_options.apps.isEmpty()) m_options.apps = d.apps;
    if (m_options.nucleo.isEmpty()) m_options.nucleo = d.nucleo;
}

Connection::~Connection()
{
    if (m_local && m_local->state() != QProcess::NotRunning) {
        m_local->disconnect(this);
        m_local->terminate();
        if (!m_local->waitForFinished(5000)) m_local->kill();
        m_local->waitForFinished(2000);
    }
}

QString Connection::describe() const
{
    if (!m_options.local) return QStringLiteral("server %1").arg(m_options.server.toString());
    return QStringLiteral("local Nucleo on port %1 (storage %2)").arg(m_url.port()).arg(m_options.storage);
}

void Connection::ready(const QUrl &url)
{
    m_url = url;
    m_client = new NucleoClient(url, m_app, this);
    emit connected(m_client);
}

void Connection::start()
{
    if (!m_options.local) {
        QTimer::singleShot(0, this, [this] { ready(m_options.server); });
        return;
    }
    if (!QFileInfo(m_options.nucleo).isExecutable()) {
        QTimer::singleShot(0, this, [this] { emit failed(QStringLiteral("%1 is not an executable nucleo program").arg(m_options.nucleo)); });
        return;
    }
    QDir().mkpath(m_options.storage);
    QDir().mkpath(m_options.apps);
    m_local = new QProcess(this);
    m_local->setProcessChannelMode(QProcess::SeparateChannels);
    m_local->setProgram(m_options.nucleo);
    // The local Nucleo stops with the window however the window ends (also SIGTERM or a crash).
    m_local->setChildProcessModifier([] { ::prctl(PR_SET_PDEATHSIG, SIGTERM); });
    QStringList args{QStringLiteral("--local"), QStringLiteral("--storage"), m_options.storage, QStringLiteral("--apps"),
                     m_options.apps, QStringLiteral("--port"), QStringLiteral("0")};
    if (!m_options.tableTargets.isEmpty()) args << QStringLiteral("--table-targets") << m_options.tableTargets;
    if (!m_options.trainingRoot.isEmpty()) args << QStringLiteral("--training-root") << m_options.trainingRoot;
    m_local->setArguments(args);
    auto timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(m_local, &QProcess::readyReadStandardOutput, this, [this, timer] {
        m_localOut += m_local->readAllStandardOutput();
        static const QRegularExpression re(QStringLiteral("(?m)^port ([0-9]+)$"));
        const auto m = re.match(QString::fromUtf8(m_localOut));
        if (m.hasMatch() && !m_client) {
            timer->stop();
            ready(QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m.captured(1))));
        }
    });
    connect(m_local, &QProcess::finished, this, [this, timer](int code, QProcess::ExitStatus) {
        timer->stop();
        const QString err = QString::fromUtf8(m_local->readAllStandardError()).trimmed().right(800);
        emit failed(QStringLiteral("the local Nucleo stopped (exit %1): %2").arg(code).arg(err));
    });
    connect(m_local, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) emit failed(QStringLiteral("cannot start %1: %2").arg(m_options.nucleo, m_local->errorString()));
    });
    connect(timer, &QTimer::timeout, this, [this] {
        emit failed(QStringLiteral("the local Nucleo did not report its port within 30 s"));
        m_local->kill();
    });
    m_local->start();
    timer->start(30000);
}

}
