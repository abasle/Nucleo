#include "ChillerDevice.h"
#include "SimulatedChiller.h"

std::unique_ptr<ChillerDevice> createChillerDevice(const QJsonObject &config, QString *error)
{
    const QString type = config.value("type").toString();
    if (type == QLatin1String("simulated")) return std::make_unique<SimulatedChiller>(config);
    if (error) *error = QStringLiteral("device: unknown type \"%1\" (known: simulated)").arg(type);
    return nullptr;
}
