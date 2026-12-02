#pragma once

#include <filesystem>
#include <memory>
#include <optional>

#include "model.hpp"

namespace odb {

std::unique_ptr<Job> loadJob(const std::filesystem::path &path, const std::string &stepName = "");

// bounding box of a feature (mm); returns false for features without geometry
bool featureBBox(const FeatureFile &ff, const Feature &f, std::array<double, 4> &b);
std::optional<std::array<double, 4>> featuresBBox(const FeatureFile &ff);

}  // namespace odb
