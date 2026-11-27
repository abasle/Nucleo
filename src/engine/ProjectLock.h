#pragma once
#include <QString>

namespace nucleo {

// <project>/.nucleo.lock (design §12.2): JSON with host, pid, instance, user, since, heartbeat.
// A lock without a heartbeat for kStaleS seconds is taken over. QLockFile is not used because
// its stale detection works only on one host and the storage is shared.
class ProjectLock {
public:
    static constexpr int kStaleS = 120;
    // Takes or refreshes the lock for this instance. Returns false with the holder in *holder.
    static bool acquire(const QString &projectDir, const QString &instanceId, QString *holder);
    static void release(const QString &projectDir, const QString &instanceId);
};

}
