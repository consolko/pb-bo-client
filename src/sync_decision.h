#pragma once
#include <QJsonObject>

enum class PositionChoice { Automatic, Reader, BookOrbit };

// Pure three-way decision. Explicit choices, profile guards and journaling stay
// in the coordinator; this function cannot perform I/O or mutate progress.
enum class SyncDecision { Unchanged, Upload, ApplyRemote, Conflict };

constexpr SyncDecision decideSync(bool baselineKnown, bool localChanged, bool remoteChanged) {
    if (localChanged && !remoteChanged) return SyncDecision::Upload;
    if (remoteChanged && !localChanged) return SyncDecision::ApplyRemote;
    if (baselineKnown && !localChanged && !remoteChanged) return SyncDecision::Unchanged;
    return SyncDecision::Conflict;
}

// Called only after fresh snapshots have ruled out an already completed write.
// Neither a legacy double intent nor an unresolved choice permits a new write.
inline SyncDecision recoverSync(SyncDecision decision, const QJsonObject &state, const QString &local,
                                const QJsonObject &remote) {
    const bool ambiguous = state.contains("outgoing") && (state.contains("pending") || state.contains("pendingLocal"));
    if (ambiguous || state.value("conflictRemote").isObject()) return SyncDecision::Conflict;
    if (state.value("pending").isObject() && state.value("pending").toObject() == remote &&
        state.value("pendingLocal") == local) return SyncDecision::ApplyRemote;
    return decision;
}

inline bool hasPageNumber(const QJsonObject &remote) { return remote.contains("pageNumber") && !remote["pageNumber"].isNull(); }
// Server coordinates besides the CFI; uploading a CFI alone would discard them.
inline bool hasOtherCoordinates(const QJsonObject &remote) {
    for (const auto key : {"positionSeconds","mediaOverlayFragment","mediaOverlaySectionIndex","koboLocationSource",
                          "koboLocationType","koboLocationValue","koboContentSourceProgressPercent","koreaderProgress","narrationPercentage","narrationUpdatedAt"})
        if (remote.contains(key) && !remote[key].isNull()) return true;
    return false;
}
