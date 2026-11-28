#pragma once
#include <QJsonObject>
#include <QString>
#include <QUrl>

namespace nucleo::agent {

// The agent's settings, from the app's runtime configuration file (section "nucleo"); nothing is fixed
// at compile time (docs/instrument-apps.md §3).
struct AgentConfig {
    QUrl nucleoUrl;          // e.g. http://192.168.1.1:8740
    QString instrument;      // the instrument's name registered in Nucleo
    QString agentId;         // sent in hello and poll
    QString version;         // the program's version, sent in hello
    QString keyFile;         // one line of base64
    QString stateDir;        // outbox.json and handled.json
    int pollWaitS = 25;
    int requestTimeoutMs = 15000;
    int logBatchLines = 300;
    int logBatchBytes = 150 * 1024;
    int logFlushMs = 3000;
    int maxQueuedLines = 50000;   // oldest whole log batches are dropped beyond this
    int stateMinIntervalMs = 5000; // at most one state snapshot per interval
    int stateIdleIntervalMs = 60000; // the last snapshot is sent again after this long (0: never)
    int maxStateBytes = 200 * 1024;

    // Reads {"nucleo_url", "instrument", "agent_id", "key_file", "state_dir", optional tuning fields}.
    // version is set by the program. Unknown fields are refused.
    static bool fromJson(const QJsonObject &o, AgentConfig *out, QString *error);
    QJsonObject toJson() const;
};

}
