#pragma once
#include "nucleo/app/Devices.h"

#include <QJsonObject>

// The chiller's backends. The factory runs on the device's worker thread (DeviceRouter), so a driver
// is created, used and destroyed on one thread. A real driver adds its type here.
//   config: the "device" section, {"type": "simulated", ...}
nucleo::app::BackendFactory chillerBackendFactory(const QJsonObject &config, QString *error);
// The built-in allow-list (allowlist.json, a resource).
bool chillerSafetyPolicy(nucleo::app::SafetyPolicy *policy, QString *error);
