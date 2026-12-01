#pragma once

#include <QString>

#include "core/site_permission.h"

namespace BrowserPermissionPolicy {

enum class Decision { Deny, Grant };

// A site permission must always result from an explicit user choice. The
// default/no-answer path is deny.
constexpr Decision decisionForExplicitUserChoice(bool approved) {
  return approved ? Decision::Grant : Decision::Deny;
}

constexpr bool legacyPermissionsAreAutoGranted() { return false; }

// The capability's user-facing name ("Location", "Camera", ...).
QString featureName(SitePermission::PermissionType type);

}  // namespace BrowserPermissionPolicy
