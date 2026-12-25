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

inline bool hasPageNumber(const QJsonObject &remote) { return remote.contains("pageNumber") && !remote["pageNumber"].isNull(); }
// Server coordinates besides the CFI; uploading a CFI alone would discard them.
inline bool hasOtherCoordinates(const QJsonObject &remote) {
    for (const auto key : {"positionSeconds","mediaOverlayFragment","mediaOverlaySectionIndex","koboLocationSource",
                          "koboLocationType","koboLocationValue","koboContentSourceProgressPercent","koreaderProgress","narrationPercentage","narrationUpdatedAt"})
        if (remote.contains(key) && !remote[key].isNull()) return true;
    return false;
}
