#pragma once
#include <QJsonObject>
#include <QString>
#include <memory>
#include <stdexcept>

// The chiller's driver interface. Every call may block (serial line, vendor DLL); chiller_core calls it
// only on the device's worker thread (nucleo::app::Worker), with a timeout. A failure throws.
class ChillerDevice {
public:
    virtual ~ChillerDevice() = default;
    virtual void open() = 0;
    virtual double temperature() = 0; // degrees C
    virtual double setpoint() = 0;
    virtual void setSetpoint(double celsius) = 0;
    virtual bool running() = 0;
    virtual void setRunning(bool on) = 0;
    virtual QString model() = 0;
};

// From the "device" section of the configuration: {"type": "simulated", ...}. A real driver adds its type here.
std::unique_ptr<ChillerDevice> createChillerDevice(const QJsonObject &config, QString *error);
