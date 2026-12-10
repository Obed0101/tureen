// Well-known directories of an app (path module) and the scope variables
// for the policy engine. No PAL dependency, so tools can use it.
#pragma once

#include <map>
#include <string>

namespace tureen {

// Empty strings when the platform gives no answer (for example no HOME).
struct AppDirs {
  std::string app_data, app_config, app_cache, app_log;
  std::string home, temp, resource, document, download;
};

AppDirs resolve_app_dirs(const std::string &app_id);

// $APPDATA, $APPCONFIG, $APPCACHE, $APPLOG, $HOME, $TEMP, $RESOURCE,
// $DOCUMENT, $DOWNLOAD. Empty directories are left out, so patterns that
// use them match nothing.
std::map<std::string, std::string> scope_variables(const AppDirs &dirs);

// An environment variable as UTF-8 (wide API on Windows); empty if unset.
std::string env_utf8(const char *name);

}  // namespace tureen
