#pragma once
#include <QColor>
#include <QJsonObject>
#include <QString>

class QApplication;

namespace nucleo::gui {

// One colour theme per app (registration "theme": {"primary": "#rrggbb"}), design §3.
class Theme {
public:
    static void apply(QApplication &app, const QJsonObject &theme);
    static QColor primary();
    // Colour of a job state chip.
    static QColor stateColor(const QString &state);
private:
    static QColor s_primary;
};

}
