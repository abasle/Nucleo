#include "ChillerBackend.h"
#include "SimulatedChiller.h"

nucleo::app::BackendFactory chillerBackendFactory(const QJsonObject &config, QString *error)
{
    const QString type = config.value("type").toString();
    if (type == QLatin1String("simulated"))
        return [config] { return std::make_unique<SimulatedChiller>(config); };
    if (error) *error = QStringLiteral("device: unknown type \"%1\" (known: simulated)").arg(type);
    return {};
}

bool chillerSafetyPolicy(nucleo::app::SafetyPolicy *policy, QString *error)
{
    Q_INIT_RESOURCE(chiller_allowlist); // the resource of a static library
    return policy->loadFile(QStringLiteral(":/chiller/allowlist.json"), error);
}
