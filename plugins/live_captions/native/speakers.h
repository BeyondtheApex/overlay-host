#pragma once
#include "merge.h"
#include "meeting_native.h"

namespace captions {
// Activity is ordered, non-overlapping and already on the cloud stream timeline.
// No text edits: finalized boundaries stabilize identity while preserving turns.
void assign_cloud_speakers(Json &cloud, const std::deque<mn_activity> &activity, bool sentences);
bool apply_speaker_spans(Json &tokens, const Json &spans);
} // namespace captions
