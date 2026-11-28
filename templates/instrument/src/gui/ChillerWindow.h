#pragma once
#include "nucleo/app/LocalLink.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>

// The chiller's window: a client of chillerd only (it holds no device and no Nucleo link). Every
// action is a command on the local link; nothing asks for confirmation.
class ChillerWindow : public QMainWindow {
    Q_OBJECT
public:
    ChillerWindow(nucleo::app::LocalClient *client, QWidget *parent = nullptr);

private:
    void send(const QString &cmd, const QJsonObject &args = {});
    void showState(const QJsonObject &state);
    void showStatus(const QJsonObject &status);
    void refresh();

    nucleo::app::LocalClient *m_client;
    QLabel *m_temp, *m_setpoint, *m_running, *m_link, *m_control, *m_message;
    QDoubleSpinBox *m_newSetpoint;
    QCheckBox *m_linkOn;
    QPushButton *m_take;
    bool m_localControl = false;
};
