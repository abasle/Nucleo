#include "ChillerWindow.h"

#include <QDateTime>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QStatusBar>
#include <QVBoxLayout>

namespace {
// A state value {"value", "stale"}: "unknown" when stale.
QString text(const QJsonObject &v, const QString &unit = {})
{
    if (v.value("stale").toBool() || v.value("value").isNull()) return QStringLiteral("unknown");
    const QJsonValue x = v.value("value");
    if (x.isBool()) return x.toBool() ? QStringLiteral("yes") : QStringLiteral("no");
    if (x.isDouble()) return QString::number(x.toDouble(), 'f', 2) + unit;
    return x.toString();
}
// ISO UTC → local dd/MM/yyyy HH:mm:ss for display.
QString shown(const QString &iso)
{
    const QDateTime t = QDateTime::fromString(iso, Qt::ISODateWithMs);
    return t.isValid() ? t.toLocalTime().toString(QStringLiteral("dd/MM/yyyy HH:mm:ss")) : iso;
}
}

ChillerWindow::ChillerWindow(nucleo::app::LocalClient *client, QWidget *parent) : QMainWindow(parent), m_client(client)
{
    setWindowTitle(QStringLiteral("Chiller"));
    auto *central = new QWidget;
    auto *v = new QVBoxLayout(central);
    auto *form = new QFormLayout;
    m_temp = new QLabel;
    m_setpoint = new QLabel;
    m_running = new QLabel;
    m_link = new QLabel;
    m_control = new QLabel;
    m_control->setWordWrap(true);
    form->addRow(QStringLiteral("Temperature"), m_temp);
    form->addRow(QStringLiteral("Setpoint"), m_setpoint);
    form->addRow(QStringLiteral("Cooling"), m_running);
    form->addRow(QStringLiteral("Nucleo link"), m_link);
    form->addRow(QStringLiteral("Control"), m_control);
    v->addLayout(form);

    auto *row = new QHBoxLayout;
    m_newSetpoint = new QDoubleSpinBox;
    m_newSetpoint->setRange(4, 40);
    m_newSetpoint->setDecimals(1);
    m_newSetpoint->setSuffix(QStringLiteral(" °C"));
    auto *apply = new QPushButton(QStringLiteral("Set"));
    auto *start = new QPushButton(QStringLiteral("Start"));
    auto *stop = new QPushButton(QStringLiteral("Stop"));
    row->addWidget(m_newSetpoint);
    row->addWidget(apply);
    row->addWidget(start);
    row->addWidget(stop);
    v->addLayout(row);

    auto *row2 = new QHBoxLayout;
    m_take = new QPushButton(QStringLiteral("Take control"));
    m_linkOn = new QCheckBox(QStringLiteral("Nucleo link on"));
    row2->addWidget(m_take);
    row2->addWidget(m_linkOn);
    row2->addStretch();
    v->addLayout(row2);
    m_message = new QLabel;
    statusBar()->addWidget(m_message, 1);
    setCentralWidget(central);

    connect(apply, &QPushButton::clicked, this, [this] { send(QStringLiteral("set_setpoint"), {{"value", m_newSetpoint->value()}}); });
    connect(start, &QPushButton::clicked, this, [this] { send(QStringLiteral("start")); });
    connect(stop, &QPushButton::clicked, this, [this] { send(QStringLiteral("stop")); });
    connect(m_take, &QPushButton::clicked, this, [this] {
        send(m_localControl ? QStringLiteral("release_control") : QStringLiteral("take_control"), m_localControl ? QJsonObject() : QJsonObject{{"by", qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER"))}});
    });
    connect(m_linkOn, &QCheckBox::clicked, this, [this](bool on) { send(QStringLiteral("link"), {{"on", on}}); });
    connect(m_client, &nucleo::app::LocalClient::event, this, [this](const QString &name, const QJsonObject &data) {
        if (name == QLatin1String("state")) showState(data);
        else if (name == QLatin1String("status")) showStatus(data);
    });
    connect(m_client, &nucleo::app::LocalClient::disconnected, this, [this] { m_message->setText(QStringLiteral("chillerd has stopped")); });
    refresh();
}

void ChillerWindow::refresh()
{
    m_client->call(QStringLiteral("get_state"), {}, [this](bool ok, const QJsonObject &r, const QString &, const QString &) { if (ok) showState(r); });
    m_client->call(QStringLiteral("status"), {}, [this](bool ok, const QJsonObject &r, const QString &, const QString &) { if (ok) showStatus(r); });
}

void ChillerWindow::send(const QString &cmd, const QJsonObject &args)
{
    m_client->call(cmd, args, [this, cmd](bool ok, const QJsonObject &, const QString &code, const QString &message) {
        m_message->setText(ok ? QStringLiteral("%1: done").arg(cmd) : QStringLiteral("%1: %2 (%3)").arg(cmd, message, code));
        refresh();
    });
}

void ChillerWindow::showState(const QJsonObject &state)
{
    const QJsonObject c = state.value("chiller").toObject();
    m_temp->setText(text(c.value("temperature_c").toObject(), QStringLiteral(" °C")));
    m_setpoint->setText(text(c.value("setpoint_c").toObject(), QStringLiteral(" °C")));
    m_running->setText(text(c.value("running").toObject()));
}

void ChillerWindow::showStatus(const QJsonObject &s)
{
    m_localControl = s.value("local_control").toBool();
    m_take->setText(m_localControl ? QStringLiteral("Give control back") : QStringLiteral("Take control"));
    m_linkOn->setChecked(s.value("link_enabled").toBool());
    m_linkOn->setEnabled(s.value("link").toString() != QLatin1String("not configured"));
    m_link->setText(s.value("link").toString());
    const QJsonObject remote = s.value("lease").toObject().value("remote").toObject();
    if (m_localControl) m_control->setText(QStringLiteral("local operator (%1): remote control is refused").arg(s.value("local_by").toString()));
    else if (!remote.isEmpty())
        m_control->setText(QStringLiteral("remote: %1 until %2").arg(remote.value("on_behalf_of").toString(remote.value("by").toString()), shown(remote.value("expires").toString())));
    else m_control->setText(QStringLiteral("free (local commands always allowed)"));
}
