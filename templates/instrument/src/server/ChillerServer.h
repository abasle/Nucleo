#pragma once
#include "ChillerCore.h"

#include "nucleo/agent/Agent.h"
#include "nucleo/app/AppConfig.h"
#include "nucleo/app/LocalLink.h"

#include <QObject>
#include <memory>

// chillerd: owns the device (through ChillerCore), answers the local link (GUI, CLI) and, when
// configured, is the instrument's agent in Nucleo. The local operator always comes first.
class ChillerServer : public QObject {
    Q_OBJECT
public:
    explicit ChillerServer(QObject *parent = nullptr);
    ~ChillerServer() override;
    bool start(const nucleo::app::AppConfig &config, QString *error);
    void shutdown();

private:
    void onLocalRequest(const nucleo::app::Request &req, nucleo::app::Respond respond);
    void onRemoteCommand(const nucleo::agent::Command &c);
    void publishState();
    QJsonObject status() const;

    std::unique_ptr<ChillerCore> m_core;
    nucleo::app::LocalServer m_local;
    std::unique_ptr<nucleo::agent::Agent> m_agent;
    QTimer m_stateTimer;
    bool m_stopping = false;
};
