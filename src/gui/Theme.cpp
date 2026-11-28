#include "nucleo/gui/Theme.h"

#include <QApplication>
#include <QPalette>
#include <QStyleFactory>

namespace nucleo::gui {

QColor Theme::s_primary = QColor(QStringLiteral("#2b6cb0"));

void Theme::apply(QApplication &app, const QJsonObject &theme)
{
    const QColor c(theme.value("primary").toString());
    if (c.isValid()) s_primary = c;
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QPalette p = app.palette();
    p.setColor(QPalette::Highlight, s_primary);
    p.setColor(QPalette::HighlightedText, Qt::white);
    p.setColor(QPalette::Link, s_primary);
    app.setPalette(p);
    app.setStyleSheet(QStringLiteral(
        "QPushButton[primary=\"true\"] { background: %1; color: white; border: none; padding: 5px 12px; border-radius: 3px; }"
        "QPushButton[primary=\"true\"]:disabled { background: #a0aec0; }"
        "QFrame#jobCard { border: 1px solid #cbd5e0; border-radius: 4px; background: palette(base); }"
        "QFrame#jobCard[selected=\"true\"] { border: 2px solid %1; }"
        "QLabel#stateChip { color: white; border-radius: 3px; padding: 1px 6px; font-weight: bold; }"
        "QLabel.fieldError { color: #c53030; }").arg(s_primary.name()));
}

QColor Theme::primary() { return s_primary; }

QColor Theme::stateColor(const QString &s)
{
    if (s == QLatin1String("succeeded")) return QColor(QStringLiteral("#2f855a"));
    if (s == QLatin1String("failed")) return QColor(QStringLiteral("#c53030"));
    if (s == QLatin1String("cancelled")) return QColor(QStringLiteral("#718096"));
    if (s == QLatin1String("running") || s == QLatin1String("finishing")) return s_primary;
    if (s == QLatin1String("paused")) return QColor(QStringLiteral("#b7791f"));
    if (s == QLatin1String("queued") || s == QLatin1String("waiting")) return QColor(QStringLiteral("#805ad5"));
    return QColor(QStringLiteral("#4a5568")); // draft
}

}
