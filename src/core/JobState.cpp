#include "nucleo/core/JobState.h"

namespace nucleo {

namespace {
struct Name { JobState state; const char *text; };
constexpr Name kNames[] = {
    {JobState::Draft, "draft"},         {JobState::Waiting, "waiting"},
    {JobState::Queued, "queued"},       {JobState::Running, "running"},
    {JobState::Paused, "paused"},       {JobState::Finishing, "finishing"},
    {JobState::Succeeded, "succeeded"}, {JobState::Failed, "failed"},
    {JobState::Cancelled, "cancelled"},
};
} // namespace

QString toString(JobState state)
{
    for (const auto &n : kNames)
        if (n.state == state)
            return QString::fromLatin1(n.text);
    return {};
}

std::optional<JobState> jobStateFromString(const QString &text)
{
    for (const auto &n : kNames)
        if (text == QLatin1String(n.text))
            return n.state;
    return std::nullopt;
}

bool isTerminal(JobState s)
{
    return s == JobState::Succeeded || s == JobState::Failed || s == JobState::Cancelled;
}

bool isActive(JobState s)
{
    return s == JobState::Waiting || s == JobState::Queued || s == JobState::Running
        || s == JobState::Paused || s == JobState::Finishing;
}

bool canMove(JobState from, JobState to)
{
    using S = JobState;
    switch (from) {
    case S::Draft:     return to == S::Waiting || to == S::Cancelled;
    case S::Waiting:   return to == S::Queued || to == S::Failed || to == S::Cancelled || to == S::Draft;
    case S::Queued:    return to == S::Running || to == S::Failed || to == S::Cancelled || to == S::Draft
                           || to == S::Finishing; // SLURM job that ended between two polls
    case S::Running:   return to == S::Paused || to == S::Finishing || to == S::Cancelled || to == S::Failed;
    case S::Paused:    return to == S::Running || to == S::Cancelled || to == S::Failed; // failed: process lost
    case S::Finishing: return to == S::Succeeded || to == S::Failed || to == S::Cancelled; // cancelled: after its committed rows
    case S::Succeeded:
    case S::Failed:
    case S::Cancelled: return to == S::Draft; // rerun
    }
    return false;
}

} // namespace nucleo
