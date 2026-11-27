#pragma once
#include <QString>
#include <optional>

namespace nucleo {

// The job states of design §5. The transition table lives only in canMove().
enum class JobState { Draft, Waiting, Queued, Running, Paused, Finishing, Succeeded, Failed, Cancelled };

QString toString(JobState state);
std::optional<JobState> jobStateFromString(const QString &text);
bool canMove(JobState from, JobState to);
bool isTerminal(JobState state);
bool isActive(JobState state); // waiting, queued, running, paused, finishing

} // namespace nucleo
