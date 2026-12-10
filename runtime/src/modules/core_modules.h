// Core modules of Phase 3: app, window, event, path and os
// (runtime/ops/*.json, generated reference in docs/reference/).
// Each handler trusts that the runtime already checked the permission,
// validated the arguments against the generated spec and checked scopes.
#pragma once

#include <map>
#include <string>

#include "app_dirs.h"
#include "manifest.h"
#include "runtime.h"

namespace tureen {

void register_core_modules(Runtime &rt, const AppInfo &app, const AppDirs &dirs);

// Runtime version reported by app.getInfo.
const char *runtime_version();

}  // namespace tureen
