#pragma once
#include <QJsonObject>
#include <QString>

namespace nucleo {

// Outcome of an engine operation; `code` is empty on success (design §11.2 error codes).
struct Result {
    int http = 200;
    QString code;
    QString message;
    QJsonObject details;
    bool ok() const { return code.isEmpty(); }
    static Result fail(int http, const QString &code, const QString &message, const QJsonObject &details = {})
    {
        return Result{http, code, message, details};
    }
    QJsonObject toJson() const { return {{"error", QJsonObject{{"code", code}, {"message", message}, {"details", details}}}}; }
};

}
