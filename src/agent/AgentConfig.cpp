#include "nucleo/agent/AgentConfig.h"

#include <QStringList>

namespace nucleo::agent {

bool AgentConfig::fromJson(const QJsonObject &o, AgentConfig *out, QString *error)
{
    static const QStringList known = {"nucleo_url", "instrument", "agent_id", "key_file", "state_dir", "poll_wait_s",
                                      "request_timeout_ms", "log_batch_lines", "log_batch_bytes", "log_flush_ms",
                                      "max_queued_lines", "state_min_interval_ms", "state_idle_interval_ms", "max_state_bytes"};
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!known.contains(it.key())) {
            if (error) *error = QStringLiteral("nucleo: unknown field %1").arg(it.key());
            return false;
        }
    AgentConfig c;
    c.nucleoUrl = QUrl(o.value("nucleo_url").toString());
    c.instrument = o.value("instrument").toString();
    c.agentId = o.value("agent_id").toString();
    c.keyFile = o.value("key_file").toString();
    c.stateDir = o.value("state_dir").toString();
    c.pollWaitS = o.value("poll_wait_s").toInt(c.pollWaitS);
    c.requestTimeoutMs = o.value("request_timeout_ms").toInt(c.requestTimeoutMs);
    c.logBatchLines = o.value("log_batch_lines").toInt(c.logBatchLines);
    c.logBatchBytes = o.value("log_batch_bytes").toInt(c.logBatchBytes);
    c.logFlushMs = o.value("log_flush_ms").toInt(c.logFlushMs);
    c.maxQueuedLines = o.value("max_queued_lines").toInt(c.maxQueuedLines);
    c.stateMinIntervalMs = o.value("state_min_interval_ms").toInt(c.stateMinIntervalMs);
    c.stateIdleIntervalMs = o.value("state_idle_interval_ms").toInt(c.stateIdleIntervalMs);
    c.maxStateBytes = o.value("max_state_bytes").toInt(c.maxStateBytes);
    if (!c.nucleoUrl.isValid() || c.nucleoUrl.scheme() != QLatin1String("http") || c.instrument.isEmpty()
        || c.agentId.isEmpty() || c.keyFile.isEmpty() || c.stateDir.isEmpty()) {
        if (error) *error = QStringLiteral("nucleo: nucleo_url (http://...), instrument, agent_id, key_file and state_dir are required");
        return false;
    }
    if (c.pollWaitS < 0 || c.pollWaitS > 25 || c.logBatchLines < 1 || c.logBatchBytes < 1024 || c.logBatchBytes > 4 * 1024 * 1024) {
        if (error) *error = QStringLiteral("nucleo: poll_wait_s 0-25, log_batch_lines >= 1, log_batch_bytes 1 KiB - 4 MiB");
        return false;
    }
    *out = c;
    return true;
}

QJsonObject AgentConfig::toJson() const
{
    return {{"nucleo_url", nucleoUrl.toString()}, {"instrument", instrument}, {"agent_id", agentId}, {"key_file", keyFile},
            {"state_dir", stateDir}, {"poll_wait_s", pollWaitS}, {"request_timeout_ms", requestTimeoutMs},
            {"log_batch_lines", logBatchLines}, {"log_batch_bytes", logBatchBytes}, {"log_flush_ms", logFlushMs},
            {"max_queued_lines", maxQueuedLines}, {"state_min_interval_ms", stateMinIntervalMs},
            {"state_idle_interval_ms", stateIdleIntervalMs}, {"max_state_bytes", maxStateBytes}};
}

}
