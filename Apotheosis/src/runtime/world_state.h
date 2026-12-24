#pragma once
#include "control/world_types.h"
class Config;
namespace runtime {
// Called under configMutex; keep metre calibration valid when only the crop height changes.
void setAdaptiveInferenceSize(Config& config, bool enabled);
void migrateAdaptiveCropReferences(Config& config);
// Geometry/model identity for range calibration; aim FOV and sensitivity do not enter it.
std::string worldContextKey(const Config& cfg);
control::WorldSettings worldSettingsFor(const Config& cfg);
// Detection/depth metadata only; never takes or waits for a background image.
void observeWorld(const std::vector<control::Candidate>& candidates, const control::WorldSettings& settings,
                  const std::string& context, int width, int height, uint64_t sequence,
                  int64_t capturedUs, int64_t nowUs, const std::shared_ptr<const control::DepthFrame>& depth);
std::shared_ptr<const control::WorldView> readWorldObservation(uint64_t sequence, int64_t capturedUs);
void publishWorldDecision(const control::WorldView& decision);
void clearWorldSelection();
void setWorldControlBank(int bank);
void setWorldControlAlgorithm(int algorithm);
void publishWorldView(control::WorldView view);
control::WorldView readWorldView();
}
