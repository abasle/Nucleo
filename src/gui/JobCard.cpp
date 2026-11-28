#include "nucleo/gui/JobCard.h"
#include "nucleo/gui/NucleoClient.h"
#include "nucleo/gui/Theme.h"

#include <QGridLayout>
#include <QJsonArray>
#include <QLabel>
#include <QProgressBar>
#include <QStyle>

namespace nucleo::gui {

JobCard::JobCard(QWidget *parent) : QFrame(parent)
{
    setObjectName(QStringLiteral("jobCard"));
    setCursor(Qt::PointingHandCursor);
    auto *g = new QGridLayout(this);
    g->setContentsMargins(8, 6, 8, 6);
    m_name = new QLabel(this);
    m_name->setStyleSheet(QStringLiteral("font-weight: bold;"));
    m_title = new QLabel(this);
    m_state = new QLabel(this);
    m_state->setObjectName(QStringLiteral("stateChip"));
    m_detail = new QLabel(this);
    m_detail->setStyleSheet(QStringLiteral("color: #718096; font-size: small;"));
    m_progress = new QProgressBar(this);
    m_progress->setMaximumHeight(8);
    m_progress->setTextVisible(false);
    m_progress->setRange(0, 1000);
    g->addWidget(m_name, 0, 0);
    g->addWidget(m_title, 0, 1);
    g->addWidget(m_state, 0, 2, Qt::AlignRight);
    g->addWidget(m_detail, 1, 0, 1, 3);
    g->addWidget(m_progress, 2, 0, 1, 3);
    g->setColumnStretch(1, 1);
}

void JobCard::setJob(const QJsonObject &s)
{
    m_job = s.value("job").toString();
    const QString state = s.value("state").toString();
    m_name->setText(m_job);
    m_title->setText(s.value("title").toString());
    m_state->setText(state);
    m_state->setStyleSheet(QStringLiteral("background: %1;").arg(Theme::stateColor(state).name()));
    QStringList parents;
    for (const auto &p : s.value("parents").toArray()) parents << p.toString();
    QString detail = QStringLiteral("%1 · %2").arg(s.value("task").toString(), s.value("mode").toString());
    if (!parents.isEmpty()) detail += QStringLiteral(" · from %1").arg(parents.join(QStringLiteral(", ")));
    if (s.value("stale").toBool()) detail += QStringLiteral(" · stale (a parent was re-run)");
    detail += QStringLiteral(" · %1").arg(displayTime(s.value("updated").toString()));
    const QJsonObject progress = s.value("progress").toObject();
    if (!progress.isEmpty() && (state == QLatin1String("running") || state == QLatin1String("paused")))
        detail += QStringLiteral(" · %1").arg(progress.value("message").toString());
    m_detail->setText(detail);
    m_progress->setVisible(!progress.isEmpty() && state != QLatin1String("draft"));
    m_progress->setValue(int(progress.value("fraction").toDouble() * 1000));
}

void JobCard::setSelected(bool selected)
{
    setProperty("selected", selected);
    style()->unpolish(this);
    style()->polish(this);
}

void JobCard::mousePressEvent(QMouseEvent *e)
{
    QFrame::mousePressEvent(e);
    emit clicked(m_job);
}

}
