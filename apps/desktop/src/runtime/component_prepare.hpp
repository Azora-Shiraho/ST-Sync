#pragma once

#include "engine/install_plan.hpp"
#include <QString>

namespace stsync::desktop {
// Only called after an explicit download confirmation. Never touches instance data.
QString prepare_missing_components(const InstallRequest& request, InstallTools* tools,
                                   const std::function<bool()>& cancelled,
                                   const std::function<void(const QString&)>& progress);
}
