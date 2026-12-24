cmake_minimum_required(VERSION 3.21)
project(tureen_runtime VERSION 0.6.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# ci/check_hardening.py reads compile_commands.json (Makefile and Ninja generators).
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(TUREEN_PAL auto CACHE STRING "Platform layer: auto, gtk, win, cocoa or none")
option(TUREEN_TESTS "Build unit tests with the fake PAL" ON)
option(TUREEN_FUZZ "Build libFuzzer targets (Clang)" OFF)
option(TUREEN_SANITIZE "Build with ASan and UBSan" OFF)
option(TUREEN_TSAN "Build with ThreadSanitizer (not with TUREEN_SANITIZE)" OFF)
option(TUREEN_SAFETY_REPORT "Clang only: report-only Layer 1 warnings of the C++ safety profile" OFF)
option(TUREEN_HARDENING "Layer 0 hardening flags of the C++ safety profile (OFF only to measure their cost: it restores the build from before cmake/Hardening.cmake)" ON)
option(TUREEN_APPS "Build the hello, stream and bench apps" ON)
option(TUREEN_CLI "Build the tureen CLI" ON)
option(TUREEN_WV2_STATIC "Windows: link Microsoft's static WebView2 loader (MSVC ABI)" OFF)

if(TUREEN_PAL STREQUAL "auto")
  if(ANDROID)
    set(TUREEN_PAL android)
  elseif(WIN32)
    set(TUREEN_PAL win)
  elseif(APPLE)
    set(TUREEN_PAL cocoa)
  else()
    set(TUREEN_PAL gtk)
  endif()
endif()

# Hardening flags validated in experiments/phase1/hardening.
if(MSVC)
  add_compile_options(/W4 /permissive- /guard:cf /GS /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _MSVC_STL_HARDENING=1)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")  # clang-cl
    add_compile_options(-Wno-unused-parameter -ftrivial-auto-var-init=zero
      -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all)
  else()
    add_compile_options(/sdl /wd4100)
  endif()
  add_link_options(/guard:cf /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT)
  list(APPEND TUREEN_HARDENING_REPORT "applied flag /GS" "applied flag /guard:cf"
    "applied define _MSVC_STL_HARDENING=1")
  if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    list(APPEND TUREEN_HARDENING_REPORT "applied flag -ftrivial-auto-var-init=zero"
      "applied flag -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all")
  endif()
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -fstack-protector-strong)
  list(APPEND TUREEN_HARDENING_REPORT "applied flag -fstack-protector-strong")
  # Layer 0 of the C++ safety profile: flags from cmake/hardening.flags, library
  # hardening by standard library, and _FORTIFY_SOURCE.
  if(TUREEN_HARDENING)
    include(cmake/Hardening.cmake)
  else()
    # Measurement baseline (ci/linux.sh stage hardening-bench): the flags the
    # build had before cmake/Hardening.cmake existed. Not for releases.
    if(NOT TUREEN_SANITIZE AND NOT TUREEN_FUZZ AND CMAKE_BUILD_TYPE MATCHES "Rel")
      add_compile_definitions(_FORTIFY_SOURCE=3)
      list(APPEND TUREEN_HARDENING_REPORT "applied define _FORTIFY_SOURCE=3")
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU" AND NOT WIN32)
      add_compile_definitions(_GLIBCXX_ASSERTIONS)
      list(APPEND TUREEN_HARDENING_REPORT "applied define _GLIBCXX_ASSERTIONS")
    endif()
    list(APPEND TUREEN_HARDENING_REPORT "hardening disabled")
  endif()
  if(NOT WIN32 AND NOT APPLE)
    add_link_options(-Wl,-z,relro,-z,now -Wl,-z,noexecstack)
  endif()
  # Drop unreferenced functions and data from the static libraries.
  add_compile_options(-ffunction-sections -fdata-sections)
  if(APPLE)
    add_link_options(-Wl,-dead_strip)
  else()
    add_link_options(-Wl,--gc-sections)
  endif()
endif()
if(TUREEN_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()
if(TUREEN_SANITIZE AND TUREEN_TSAN)
  message(FATAL_ERROR "TUREEN_TSAN cannot be combined with TUREEN_SANITIZE (ASan)")
endif()
if(TUREEN_TSAN)
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()
if(TUREEN_SAFETY_REPORT)
  include(cmake/SafetyReport.cmake)
endif()

# Apply diagnostics to owned translation units only, including sources added
# by optional targets after configuration. Do not change dependency flags.
function(tureen_strict_sources)
  get_property(targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  set(owned)
  foreach(target IN LISTS targets)
    get_target_property(sources "${target}" SOURCES)
    foreach(source IN LISTS sources)
      if(source MATCHES "^(src/|apps/|[.][.]/cli/src/)" AND NOT source MATCHES "^src/generated/")
        list(APPEND owned "${source}")
      endif()
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES owned)
  if(MSVC)
    set(strict /WX)
  else()
    set(strict -Werror)
  endif()
  if(owned)
    set_property(SOURCE ${owned} APPEND PROPERTY COMPILE_OPTIONS "${strict}")
  endif()
endfunction()
cmake_language(DEFER CALL tureen_strict_sources)
# What the build applied, for ci/check_hardening.py. Never claim more than this.
string(JOIN "\n" _tureen_hardening_text ${TUREEN_HARDENING_REPORT})
file(WRITE "${CMAKE_BINARY_DIR}/tureen-hardening.txt" "${_tureen_hardening_text}\n")

find_package(Threads REQUIRED)
set(EMBED "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake")

# ---- bridge script ----
set(BRIDGE_CPP "${CMAKE_CURRENT_BINARY_DIR}/bridge_js.cpp")
add_custom_command(OUTPUT "${BRIDGE_CPP}"
  COMMAND "${CMAKE_COMMAND}" -DOUT=${BRIDGE_CPP} -DSYM=tureen_bridge_js
          -DFILE=${CMAKE_CURRENT_SOURCE_DIR}/src/js/bridge.js -P "${EMBED}"
  DEPENDS src/js/bridge.js "${EMBED}" VERBATIM)

# ---- JSON parser, shared by the core and the host tools ----
add_library(tureen_json STATIC src/core/json.cpp)
target_include_directories(tureen_json PUBLIC include src/core)

# ---- operation definitions (specs/decisions/0008-operation-definitions.md) ----
# tureen-opgen turns ops/*.json into src/generated/ops.cpp, the TypeScript
# SDK and the reference docs. The outputs are committed; `generate` refreshes
# them and CI checks that they did not drift.
set(TUREEN_GENERATED_OPS "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/ops.cpp")
if(NOT CMAKE_CROSSCOMPILING)
  add_executable(tureen-opgen tools/opgen.cpp)
  target_link_libraries(tureen-opgen PRIVATE tureen_json)
  add_custom_target(generate
    COMMAND tureen-opgen "${CMAKE_CURRENT_SOURCE_DIR}/.."
    DEPENDS tureen-opgen VERBATIM)
endif()
if(NOT EXISTS "${TUREEN_GENERATED_OPS}")
  message(WARNING "src/generated/ops.cpp is missing: only tureen-opgen is built. Run the generate target.")
  return()
endif()

# ---- policy: operation specs, capabilities, tureen.json, app directories ----
# No PAL dependency: the CLI links it too.
add_library(tureen_policy STATIC
  src/core/ops.cpp src/core/policy.cpp src/core/manifest.cpp src/core/plugin_model.cpp src/core/app_dirs.cpp "${TUREEN_GENERATED_OPS}")
target_link_libraries(tureen_policy PUBLIC tureen_json)
if(WIN32)
  target_link_libraries(tureen_policy PUBLIC shell32 ole32)
endif()

# ---- asset pack format (Phase 5), shared by the CLI and the release runtime ----
add_library(tureen_pack STATIC src/core/pack.cpp)
target_include_directories(tureen_pack PUBLIC src/core)

# ---- core (platform independent) ----
add_library(tureen_core STATIC src/core/util.cpp src/core/asset_file.cpp src/core/grant_store.cpp
  src/core/window_state.cpp src/core/runtime.cpp src/plugins/sidecar_protocol.cpp
  src/plugins/sidecar_supervisor.cpp "${BRIDGE_CPP}")
target_include_directories(tureen_core PUBLIC include src/core src/plugins src)
target_link_libraries(tureen_core PUBLIC tureen_policy Threads::Threads)

# ---- modules: core (app, window, event, path, os), and the Phase 6 standard
# and optional modules in a second library that only executables with the
# standard or full profile link (ADR 0010). They call the PAL; executables
# link one. ----
add_library(tureen_modules STATIC src/modules/core_modules.cpp)
target_include_directories(tureen_modules PUBLIC src/modules src)
target_link_libraries(tureen_modules PUBLIC tureen_core)
add_library(tureen_std_modules STATIC src/modules/std_modules.cpp src/modules/fs_modules.cpp
  src/modules/process_module.cpp src/modules/desktop_modules.cpp src/modules/updater_module.cpp)
target_link_libraries(tureen_std_modules PUBLIC tureen_modules)
target_compile_definitions(tureen_std_modules PUBLIC TUREEN_STD_MODULES)

function(tureen_embed_dir target dir sym)
  set(out "${CMAKE_CURRENT_BINARY_DIR}/${target}_${sym}.cpp")
  file(GLOB_RECURSE deps CONFIGURE_DEPENDS "${dir}/*")
  add_custom_command(OUTPUT "${out}"
    COMMAND "${CMAKE_COMMAND}" -DOUT=${out} -DSYM=${sym} -DDIR=${dir} -P "${EMBED}"
    DEPENDS ${deps} "${EMBED}" VERBATIM)
  target_sources(${target} PRIVATE "${out}")
endfunction()

# ---- third-party C libraries (zstd, BLAKE3), pinned in cmake/deps.cmake ----
set(TUREEN_NEED_ZSTD OFF)
if((TUREEN_APPS AND NOT TUREEN_PAL STREQUAL "none") OR TUREEN_CLI OR TUREEN_TESTS)
  set(TUREEN_NEED_ZSTD ON)
endif()
option(TUREEN_FETCH_DEPS "Fetch zstd and BLAKE3 (needed for tureen-runtime and the store)" ${TUREEN_NEED_ZSTD})
if(TUREEN_FETCH_DEPS)
  include(cmake/deps.cmake)
  tureen_zstd()
  tureen_blake3()
endif()
if(TARGET tureen_blake3)
  target_link_libraries(tureen_core PUBLIC tureen_blake3)
  target_compile_definitions(tureen_core PUBLIC TUREEN_PLUGIN_BLAKE3)
endif()

# The updater verifies minisign signatures (OpenSSL) and BLAKE3 hashes.
# Windows: only with an OpenSSL built for the target (TUREEN_WIN_STORE, vcpkg),
# so that a host OpenSSL found by a cross toolchain is never linked.
option(TUREEN_UPDATER "Build the updater module (needs OpenSSL 3 and BLAKE3)" ON)
if(TUREEN_UPDATER AND TARGET tureen_blake3 AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE
    OR (WIN32 AND TUREEN_WIN_STORE)))
  find_package(OpenSSL 3.0 COMPONENTS Crypto)
  if(OpenSSL_FOUND)
    target_sources(tureen_std_modules PRIVATE ../cli/src/minisign.cpp)
    target_include_directories(tureen_std_modules PRIVATE ../cli/src)
    target_compile_definitions(tureen_std_modules PUBLIC TUREEN_HAVE_UPDATER)
    target_link_libraries(tureen_std_modules PUBLIC tureen_blake3 OpenSSL::Crypto)
    if(WIN32)
      # update_slots.h: CommandLineToArgvW; OpenSSL from vcpkg: crypt32, ws2_32.
      target_link_libraries(tureen_std_modules PUBLIC shell32 crypt32 ws2_32 advapi32 user32)
    endif()
  endif()
endif()

# ---- platform layer ----
if(ANDROID)
  if(NOT TARGET tureen_zstd_dec)
    include(cmake/deps.cmake)
    tureen_zstd()
  endif()
  add_library(tureen_android SHARED src/pal/android/host.cpp src/pal/pal_modules_unsupported.cpp)
  target_link_libraries(tureen_android PRIVATE tureen_modules tureen_pack tureen_zstd_dec android)
  add_library(tureen_preview SHARED src/pal/android/preview.cpp src/pairing/offer.cpp)
  target_include_directories(tureen_preview PRIVATE src/pairing)
  target_link_libraries(tureen_preview PRIVATE tureen_json tureen_pack)
  return()
endif()
if(TUREEN_PAL STREQUAL "gtk")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(WEBKIT REQUIRED IMPORTED_TARGET webkit2gtk-4.1>=2.40 gtk+-3.0 libsoup-3.0)
  add_library(tureen_pal STATIC src/pal/linux/pal_gtk.cpp src/pal/linux/pal_gtk_modules.cpp
    src/pal/linux/pal_gtk_memory.cpp)
  target_link_libraries(tureen_pal PUBLIC PkgConfig::WEBKIT)
elseif(TUREEN_PAL STREQUAL "win")
  set(TUREEN_WEBVIEW2_DIR "" CACHE PATH "Directory with WebView2.h and the loader library")
  add_library(tureen_pal STATIC src/pal/windows/pal_win.cpp src/pal/windows/pal_win_modules.cpp)
  target_include_directories(tureen_pal SYSTEM PRIVATE "${TUREEN_WEBVIEW2_DIR}")
  if(MINGW)
    target_include_directories(tureen_pal SYSTEM PRIVATE src/pal/windows/mingw)
  endif()
  target_link_libraries(tureen_pal PUBLIC ole32 shlwapi user32 shell32 uuid winhttp advapi32)
  target_compile_definitions(tureen_pal PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    WINVER=0x0A00 _WIN32_WINNT=0x0A00)
  if(TUREEN_WV2_STATIC)
    target_compile_definitions(tureen_pal PRIVATE TUREEN_WV2_STATIC)
    target_link_libraries(tureen_pal PUBLIC "${TUREEN_WEBVIEW2_DIR}/WebView2LoaderStatic.lib" advapi32)
  endif()
elseif(TUREEN_PAL STREQUAL "cocoa")
  enable_language(OBJCXX)
  add_library(tureen_pal STATIC src/pal/macos/pal_cocoa.mm src/pal/macos/pal_cocoa_modules.mm)
  target_compile_options(tureen_pal PRIVATE -fobjc-arc)
  target_link_libraries(tureen_pal PUBLIC "-framework Cocoa" "-framework WebKit" "-framework UniformTypeIdentifiers"
    "-framework UserNotifications")
endif()
if(TARGET tureen_pal)
  target_include_directories(tureen_pal PUBLIC include)
endif()

# ---- apps ----
if(TUREEN_APPS AND TARGET tureen_pal)
  # The Phase 2 and 3 apps use the core modules only; the Phase 6 apps use
  # every module.
  foreach(app hello stream bench modules desktop todo files)
    add_executable(tureen-${app} WIN32 apps/${app}/main.cpp)
    target_include_directories(tureen-${app} PRIVATE apps/common)
    if(app MATCHES "^(desktop|todo|files)$")
      target_link_libraries(tureen-${app} PRIVATE tureen_std_modules tureen_pal)
      target_compile_definitions(tureen-${app} PRIVATE TUREEN_RUNTIME_PROFILE="full")
    else()
      target_link_libraries(tureen-${app} PRIVATE tureen_modules tureen_pal)
    endif()
    tureen_embed_dir(tureen-${app} "${CMAKE_CURRENT_SOURCE_DIR}/apps/${app}/web" tureen_app_assets)
    set(manifest_cpp "${CMAKE_CURRENT_BINARY_DIR}/tureen-${app}_manifest.cpp")
    add_custom_command(OUTPUT "${manifest_cpp}"
      COMMAND "${CMAKE_COMMAND}" -DOUT=${manifest_cpp} -DSYM=tureen_app_manifest
              -DFILE=${CMAKE_CURRENT_SOURCE_DIR}/apps/${app}/tureen.json -P "${EMBED}"
      DEPENDS apps/${app}/tureen.json "${EMBED}" VERBATIM)
    target_sources(tureen-${app} PRIVATE "${manifest_cpp}")
    if(MSVC)
      target_link_options(tureen-${app} PRIVATE /ENTRY:mainCRTStartup)
    endif()
  endforeach()
endif()

# ---- dev runtime (Phase 4): loads the project from disk or a dev server ----
if(TUREEN_APPS AND TARGET tureen_pal)
  set(DEV_BRIDGE_CPP "${CMAKE_CURRENT_BINARY_DIR}/dev_bridge_js.cpp")
  add_custom_command(OUTPUT "${DEV_BRIDGE_CPP}"
    COMMAND "${CMAKE_COMMAND}" -DOUT=${DEV_BRIDGE_CPP} -DSYM=tureen_dev_bridge_js
            -DFILE=${CMAKE_CURRENT_SOURCE_DIR}/src/js/dev_bridge.js -P "${EMBED}"
    DEPENDS src/js/dev_bridge.js "${EMBED}" VERBATIM)
  set(TEST_DRIVER_CPP "${CMAKE_CURRENT_BINARY_DIR}/test_driver_js.cpp")
  add_custom_command(OUTPUT "${TEST_DRIVER_CPP}"
    COMMAND "${CMAKE_COMMAND}" -DOUT=${TEST_DRIVER_CPP} -DSYM=tureen_test_driver_js
            -DFILE=${CMAKE_CURRENT_SOURCE_DIR}/src/js/test_driver.js -P "${EMBED}"
    DEPENDS src/js/test_driver.js "${EMBED}" VERBATIM)
  add_executable(tureen-dev-runtime apps/devruntime/main.cpp apps/devruntime/dev_asset_server.cpp "${DEV_BRIDGE_CPP}" "${TEST_DRIVER_CPP}")
  target_link_libraries(tureen-dev-runtime PRIVATE tureen_std_modules tureen_pal)
  target_compile_definitions(tureen-dev-runtime PRIVATE TUREEN_DEV_ASSET_SERVER)
  if(WIN32)
    target_compile_definitions(tureen-dev-runtime PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX WINVER=0x0A00 _WIN32_WINNT=0x0A00)
    target_link_libraries(tureen-dev-runtime PRIVATE ws2_32)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TUREEN_CLI)
    set(TUREEN_PREVIEW_PROFILE full CACHE STRING "Module profile of the Linux Preview tarball")
    if(NOT TUREEN_PREVIEW_PROFILE MATCHES "^(minimal|standard|full)$")
      message(FATAL_ERROR "Unknown Preview profile")
    endif()
    set(preview_modules "|")
    file(GLOB definitions CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ops/*.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${definitions})
    foreach(def IN LISTS definitions)
      file(READ "${def}" definition)
      string(JSON tier GET "${definition}" tier)
      string(JSON module GET "${definition}" module)
      string(APPEND preview_modules "${module}:${tier}|")
    endforeach()
    add_executable(tureen-preview-runtime EXCLUDE_FROM_ALL apps/devruntime/main.cpp "${DEV_BRIDGE_CPP}" "${TEST_DRIVER_CPP}")
    target_link_libraries(tureen-preview-runtime PRIVATE tureen_std_modules tureen_pal)
    target_compile_definitions(tureen-preview-runtime PRIVATE TUREEN_PREVIEW_PROFILE="${TUREEN_PREVIEW_PROFILE}"
      TUREEN_PREVIEW_MODULES="${preview_modules}")
    add_custom_target(preview
      COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/ci/preview-pack.sh" "$<TARGET_FILE:tureen>"
              "$<TARGET_FILE:tureen-preview-runtime>" "${TUREEN_PREVIEW_PROFILE}"
              "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}"
              "$<$<TARGET_EXISTS:tureen_pairing>:$<TARGET_FILE:tureen-dev-runtime>>"
      DEPENDS tureen tureen-preview-runtime VERBATIM)
  endif()
endif()

# ---- release runtime (Phase 5): generic, loads <name>.tpak next to itself ----
if(TUREEN_APPS AND TARGET tureen_pal AND TARGET tureen_zstd_dec)
  set(TUREEN_RUNTIME_PROFILE minimal CACHE STRING "Module profile compiled into tureen-runtime")
  set_property(CACHE TUREEN_RUNTIME_PROFILE PROPERTY STRINGS minimal standard full)
  if(NOT TUREEN_RUNTIME_PROFILE MATCHES "^(minimal|standard|full)$")
    message(FATAL_ERROR "TUREEN_RUNTIME_PROFILE must be minimal, standard or full")
  endif()
  add_executable(tureen-runtime WIN32 apps/runtime/main.cpp)
  target_include_directories(tureen-runtime PRIVATE apps/common)
  if(TUREEN_RUNTIME_PROFILE STREQUAL "minimal")
    target_link_libraries(tureen-runtime PRIVATE tureen_modules tureen_pal tureen_pack tureen_zstd_dec)
  else()
    target_link_libraries(tureen-runtime PRIVATE tureen_std_modules tureen_pal tureen_pack tureen_zstd_dec)
  endif()
  target_compile_definitions(tureen-runtime PRIVATE TUREEN_RUNTIME_PROFILE="${TUREEN_RUNTIME_PROFILE}")
  if(MSVC)
    target_link_options(tureen-runtime PRIVATE /ENTRY:mainCRTStartup)
  endif()
endif()

# ---- CLI: `tureen permissions` (Phase 3), dev loop and agent commands (Phase 4),
# store and `tureen build` (Phase 5, needs OpenSSL and zlib) ----
set(TUREEN_TRUSTED_KEYS "" CACHE STRING "minisign public keys (base64, ';' separated) trusted for runtime downloads")
set(TUREEN_RELEASE_ORIGIN "" CACHE STRING "Default origin for runtime downloads (https URL)")
if(TUREEN_CLI)
  add_executable(tureen ../cli/src/main.cpp ../cli/src/permissions.cpp ../cli/src/common.cpp ../cli/src/ui.cpp
    ../cli/src/help.cpp ../cli/src/session.cpp ../cli/src/dev.cpp ../cli/src/devio.cpp ../cli/src/commands.cpp ../cli/src/mcp.cpp)
  if(WIN32)
    # Named pipes, job objects and the user SID (devio.cpp), BCryptGenRandom.
    target_compile_definitions(tureen PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX WINVER=0x0A00 _WIN32_WINNT=0x0A00)
    target_link_libraries(tureen PRIVATE advapi32 bcrypt ws2_32)
  endif()
  target_sources(tureen PRIVATE ../cli/src/migrate.cpp ../cli/src/migrate_source.cpp ../cli/src/migrate_tauri.cpp
    ../cli/src/migrate_shims.cpp)
  # Tauri compatibility shims and the SDK sources they import (tureen migrate).
  tureen_embed_dir(tureen "${CMAKE_CURRENT_SOURCE_DIR}/../cli/shims/tauri/src" tureen_tauri_shims)
  tureen_embed_dir(tureen "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/api/src" tureen_sdk_sources)
  target_sources(tureen PRIVATE ../cli/src/local_device.cpp)
  set(AGENT_REGISTRY "${CMAKE_CURRENT_BINARY_DIR}/agent_registry.cpp")
  set(AGENT_SCHEMAS "${CMAKE_CURRENT_SOURCE_DIR}/../docs/reference/operations.json")
  add_custom_command(OUTPUT "${AGENT_REGISTRY}"
    COMMAND "${CMAKE_COMMAND}" -DOUT=${AGENT_REGISTRY} -DSYM=tureen_agent_registry
      -DFILE=${AGENT_SCHEMAS} -P "${EMBED}"
    DEPENDS "${AGENT_SCHEMAS}" "${EMBED}" VERBATIM)
  target_sources(tureen PRIVATE "${AGENT_REGISTRY}")
  target_include_directories(tureen PRIVATE ../cli/src)
  target_link_libraries(tureen PRIVATE tureen_policy)
  if(TUREEN_PAL STREQUAL "gtk")
    pkg_check_modules(INSPECTOR_SOUP REQUIRED IMPORTED_TARGET libsoup-3.0)
    target_sources(tureen PRIVATE ../cli/src/inspector.cpp)
    target_compile_definitions(tureen PRIVATE TUREEN_INSPECTOR)
    target_link_libraries(tureen PRIVATE PkgConfig::INSPECTOR_SOUP)
    foreach(asset index.html inspector.js inspector.css)
      configure_file("../cli/inspector/${asset}" "inspector/${asset}" COPYONLY)
    endforeach()
  endif()
  set(TUREEN_DIST OFF)
  # Windows: OpenSSL 3 and zlib built for the target (vcpkg); opt in, so that
  # a host OpenSSL found by a cross toolchain is never linked.
  option(TUREEN_WIN_STORE "Windows: build the store and `tureen build` (OpenSSL 3 and zlib)" OFF)
  if((NOT WIN32 OR TUREEN_WIN_STORE) AND TARGET tureen_zstd AND TARGET tureen_blake3)
    find_package(OpenSSL 3.0 COMPONENTS Crypto SSL)
    find_package(ZLIB)
    if(OpenSSL_FOUND AND ZLIB_FOUND)
      set(TUREEN_DIST ON)
    else()
      message(WARNING "OpenSSL 3 or zlib not found: tureen is built without the store and `tureen build`")
    endif()
  endif()
  if(TUREEN_DIST)
    if(NOT WIN32)  # the WebView test runner and remote workers are POSIX only
      target_sources(tureen PRIVATE ../cli/src/test_runner.cpp ../cli/src/evidence.cpp ../cli/src/replay.cpp)
    endif()
    set(package_cpp "${CMAKE_CURRENT_BINARY_DIR}/package_sh.cpp")
    add_custom_command(OUTPUT "${package_cpp}"
      COMMAND "${CMAKE_COMMAND}" -DOUT=${package_cpp} -DSYM=tureen_package_sh
              -DFILE=${CMAKE_CURRENT_SOURCE_DIR}/../cli/src/package.sh -P "${EMBED}"
      DEPENDS ../cli/src/package.sh "${EMBED}" VERBATIM)
    add_library(tureen_dist STATIC ../cli/src/store.cpp ../cli/src/store_cmd.cpp ../cli/src/build.cpp
      ../cli/src/plugin.cpp ../cli/src/publish.cpp ../cli/src/minisign.cpp ../cli/src/http.cpp "${package_cpp}")
    if(WIN32)
      target_compile_definitions(tureen_dist PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX WINVER=0x0A00 _WIN32_WINNT=0x0A00)
      target_link_libraries(tureen_dist PUBLIC ws2_32 crypt32)
    else()
      target_sources(tureen_dist PRIVATE ../cli/src/worker.cpp ../cli/src/worker_tls.cpp)
    endif()
    target_include_directories(tureen_dist PUBLIC ../cli/src)
    target_compile_definitions(tureen_dist PUBLIC TUREEN_DIST
      TUREEN_TRUSTED_KEYS="${TUREEN_TRUSTED_KEYS}" TUREEN_RELEASE_ORIGIN="${TUREEN_RELEASE_ORIGIN}")
    target_link_libraries(tureen_dist PUBLIC tureen_policy tureen_pack tureen_zstd tureen_blake3
      OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB)
    target_link_libraries(tureen PRIVATE tureen_dist)
    if(TUREEN_TESTS AND NOT WIN32)
      add_executable(test_worker_job tests/test_worker_job.cpp ../cli/src/common.cpp ../cli/src/ui.cpp)
      target_link_libraries(test_worker_job PRIVATE tureen_dist)
      add_test(NAME worker_job COMMAND test_worker_job)
    endif()
    # Release tool: lays out runtime manifests and blobs for an origin.
    add_executable(tureen-release ../cli/src/release_tool.cpp ../cli/src/common.cpp ../cli/src/ui.cpp)
    target_link_libraries(tureen-release PRIVATE tureen_dist)
  endif()
endif()

# ---- tests ----
if(TUREEN_TESTS)
  enable_testing()
  add_library(example_plugin MODULE tests/plugin/echo.c)
  add_library(baseline_plugin MODULE tests/plugin/echo.cpp)
  set_target_properties(example_plugin PROPERTIES PREFIX "")
  target_include_directories(example_plugin PRIVATE include)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(example_plugin PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin/v1.map")
    target_link_options(baseline_plugin PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin/v1.map")
  endif()
  add_executable(test_plugin_abi tests/plugin/abi.cpp)
  target_include_directories(test_plugin_abi PRIVATE include)
  target_link_libraries(test_plugin_abi PRIVATE ${CMAKE_DL_LIBS})
  add_test(NAME plugin_abi COMMAND test_plugin_abi $<TARGET_FILE:example_plugin>)
  add_test(NAME plugin_v1_baseline COMMAND test_plugin_abi $<TARGET_FILE:baseline_plugin>)
  # Reference sidecar fixture for protocol, lifecycle and stream tests.
  add_executable(tureen-test-sidecar tests/sidecar/echo_sidecar.cpp src/plugins/sidecar_protocol.cpp)
  target_include_directories(tureen-test-sidecar PRIVATE src/core src/plugins)
  target_link_libraries(tureen-test-sidecar PRIVATE tureen_json)
  add_executable(tureen-test-helper-sidecar tests/sidecar/helper_sidecar.cpp)
  target_include_directories(tureen-test-helper-sidecar PRIVATE ../sdk/cpp)
  add_executable(tureen-example-hello-sidecar
    ../examples/native-extensions/hello/plugins/hello/sidecar/hello_sidecar.cpp)
  target_include_directories(tureen-example-hello-sidecar PRIVATE ../sdk/cpp)
  add_executable(test_plugin tests/test_plugin.cpp)
  target_link_libraries(test_plugin PRIVATE tureen_core tureen_fake_pal tureen_pack)
  target_include_directories(test_plugin PRIVATE tests)
  target_compile_definitions(test_plugin PRIVATE TUREEN_TEST_SIDECAR="$<TARGET_FILE:tureen-test-sidecar>"
    TUREEN_TEST_HELPER_SIDECAR="$<TARGET_FILE:tureen-test-helper-sidecar>"
    TUREEN_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME plugin_runtime COMMAND test_plugin)
  if(TUREEN_DIST)
    add_executable(test_plugin_dist tests/test_plugin_dist.cpp ../cli/src/common.cpp ../cli/src/ui.cpp)
    add_dependencies(test_plugin_dist tureen-test-sidecar)
    target_link_libraries(test_plugin_dist PRIVATE tureen_dist)
    target_include_directories(test_plugin_dist PRIVATE ../cli/src tests)
    target_compile_definitions(test_plugin_dist PRIVATE TUREEN_TEST_SIDECAR="$<TARGET_FILE:tureen-test-sidecar>"
      TUREEN_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME plugin_dist COMMAND test_plugin_dist)
  endif()
  add_library(tureen_fake_pal STATIC tests/fake_pal.cpp tests/fake_pal_modules.cpp)
  target_include_directories(tureen_fake_pal PUBLIC include tests)
  target_link_libraries(tureen_fake_pal PUBLIC Threads::Threads)
  foreach(t json util runtime ops policy pack android_resource asset)
    add_executable(test_${t} tests/test_${t}.cpp)
    target_link_libraries(test_${t} PRIVATE tureen_core tureen_fake_pal tureen_pack)
    target_include_directories(test_${t} PRIVATE tests)
    add_test(NAME ${t} COMMAND test_${t})
  endforeach()
  add_executable(test_modules tests/test_modules.cpp)
  target_link_libraries(test_modules PRIVATE tureen_std_modules tureen_fake_pal)
  target_include_directories(test_modules PRIVATE tests)
  add_test(NAME modules COMMAND test_modules)
  # Dev-only loopback asset fallback (P2b). The server is compiled into the
  # dev runtime and this test only, never into the release runtime or the CLI.
  add_executable(test_dev_asset tests/test_dev_asset.cpp apps/devruntime/dev_asset_server.cpp)
  target_link_libraries(test_dev_asset PRIVATE tureen_core)
  target_include_directories(test_dev_asset PRIVATE apps/devruntime tests)
  if(WIN32)
    target_link_libraries(test_dev_asset PRIVATE ws2_32)
  endif()
  add_test(NAME dev_asset COMMAND test_dev_asset)
  # assetUrl() lives in TypeScript; Node runs the source directly with type
  # stripping, so the test exercises the real SDK helper.
  find_program(TUREEN_NODE node)
  if(TUREEN_NODE)
    add_test(NAME asset_url COMMAND ${TUREEN_NODE} --test ${CMAKE_CURRENT_SOURCE_DIR}/tests/asset_url.mjs)
    add_test(NAME bridge_tauri COMMAND ${TUREEN_NODE} --test ${CMAKE_CURRENT_SOURCE_DIR}/tests/bridge_tauri.mjs)
    add_test(NAME bridge_stream COMMAND ${TUREEN_NODE} --test ${CMAKE_CURRENT_SOURCE_DIR}/tests/bridge_stream.mjs)
    add_test(NAME bridge_upload COMMAND ${TUREEN_NODE} --test ${CMAKE_CURRENT_SOURCE_DIR}/tests/bridge_upload.mjs)
  endif()
  # Header-only safety helpers (specs/security/CPP_SAFETY_PROFILE.md, Layer 2).
  add_executable(test_safety tests/test_safety.cpp)
  target_include_directories(test_safety PRIVATE src tests)
  target_link_libraries(test_safety PRIVATE Threads::Threads)
  add_test(NAME safety COMMAND test_safety)
  # Update slots and the launcher, with a stand-in for the packaged runtime.
  add_executable(update_standin tests/update_standin.cpp)
  add_executable(test_update_slots tests/test_update_slots.cpp)
  foreach(t update_standin test_update_slots)
    target_include_directories(${t} PRIVATE src/modules tests)
    if(WIN32)
      target_link_libraries(${t} PRIVATE shell32)
    else()
      target_link_libraries(${t} PRIVATE Threads::Threads)
    endif()
  endforeach()
  add_test(NAME update_slots COMMAND test_update_slots $<TARGET_FILE:update_standin>)
  if(NOT WIN32)
    add_executable(test_ios_host tests/test_ios_host.cpp)
    target_include_directories(test_ios_host PRIVATE src/pal/ios apps/common)
    target_link_libraries(test_ios_host PRIVATE tureen_modules tureen_fake_pal)
    add_test(NAME ios_host COMMAND test_ios_host)
  endif()
  if(TUREEN_PAL STREQUAL "cocoa")
    # The macOS PAL services of the standard modules against AppKit.
    add_executable(test_pal_cocoa tests/test_pal_cocoa.mm)
    target_include_directories(test_pal_cocoa PRIVATE tests src/pal/macos)
    target_compile_options(test_pal_cocoa PRIVATE -fobjc-arc)
    target_link_libraries(test_pal_cocoa PRIVATE tureen_pal)
    add_test(NAME pal_cocoa COMMAND test_pal_cocoa)
  endif()
endif()

# ---- CLI tests: exit codes and output of `tureen permissions` ----
if(TUREEN_CLI AND TUREEN_TESTS)
  add_executable(test_replay tests/test_replay.cpp ../cli/src/replay.cpp)
  target_link_libraries(test_replay PRIVATE tureen_json)
  add_test(NAME cli_replay_format COMMAND test_replay)
  set(fx "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/tureen.json")
  add_test(NAME cli_allowed COMMAND tureen permissions explain window.setTitle --config ${fx} --args "{\"title\":\"x\"}")
  add_test(NAME cli_set_theme COMMAND tureen permissions explain window.setTheme --config ${fx} --args "{\"theme\":\"dark\"}")
  add_test(NAME cli_no_capability COMMAND tureen permissions explain app.exit --config ${fx})
  add_test(NAME cli_deny_wins COMMAND tureen permissions explain window.close --config ${fx} --json)
  add_test(NAME cli_scope_denied COMMAND tureen permissions explain window.focus --config ${fx} --args "{\"label\":\"editor-locked\"}")
  add_test(NAME cli_scope_default COMMAND tureen permissions explain window.focus --config ${fx} --window editor-1)
  add_test(NAME cli_invalid_args COMMAND tureen permissions explain window.setSize --config ${fx} --args "{\"width\":1,\"height\":200}")
  add_test(NAME cli_unknown_op COMMAND tureen permissions explain nope.op --config ${fx})
  add_test(NAME cli_list COMMAND tureen permissions list --config ${fx} --json)
  set_tests_properties(cli_allowed PROPERTIES PASS_REGULAR_EXPRESSION "ALLOWED")
  set_tests_properties(cli_set_theme PROPERTIES PASS_REGULAR_EXPRESSION "ALLOWED")
  set_tests_properties(cli_no_capability PROPERTIES WILL_FAIL TRUE)
  set_tests_properties(cli_deny_wins PROPERTIES PASS_REGULAR_EXPRESSION "\"reason\":\"permission-denied\".*\"capability\":\"no-close\"")
  set_tests_properties(cli_scope_denied PROPERTIES PASS_REGULAR_EXPRESSION "reason: +scope-denied")
  # editor-1 has no capability at all.
  set_tests_properties(cli_scope_default PROPERTIES PASS_REGULAR_EXPRESSION "reason: +no-capability")
  set_tests_properties(cli_invalid_args PROPERTIES PASS_REGULAR_EXPRESSION "params.width")
  set_tests_properties(cli_unknown_op PROPERTIES WILL_FAIL TRUE)
  set_tests_properties(cli_list PROPERTIES PASS_REGULAR_EXPRESSION "\"permission\":\"window:close\".*\"effect\":\"deny\"")
  add_test(NAME cli_version COMMAND tureen version --json)
  set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "\"version\":\"0\\.6\\.0\"")
  if(TUREEN_DIST)
    add_test(NAME cli_build_help COMMAND tureen build --help)
    set_tests_properties(cli_build_help PROPERTIES PASS_REGULAR_EXPRESSION "--notarize <profile>")
  endif()
  # Human and machine output (specs/product/DEVELOPER_EXPERIENCE.md#human-output).
  add_test(NAME cli_help_json COMMAND tureen help --json)
  set_tests_properties(cli_help_json PROPERTIES PASS_REGULAR_EXPRESSION
    "\"name\":\"doctor\".*\"exitCodes\":.*\"code\":130,\"name\":\"interrupted\"")
  add_test(NAME cli_did_you_mean COMMAND tureen doctr)
  set_tests_properties(cli_did_you_mean PROPERTIES PASS_REGULAR_EXPRESSION "did you mean `tureen doctor`")
  add_test(NAME cli_unknown_option COMMAND tureen info --jsn)
  set_tests_properties(cli_unknown_option PROPERTIES PASS_REGULAR_EXPRESSION "unknown option --jsn \\(did you mean --json\\?\\)")
  add_test(NAME cli_error_json COMMAND tureen doctr --json)
  set_tests_properties(cli_error_json PROPERTIES PASS_REGULAR_EXPRESSION
    "\"code\":\"E_USAGE\".*\"hint\":\"did you mean `tureen doctor`\\?\",\"docs\":\"[^\"]*errors\\.md#e_usage\",\"exit\":2")
  add_test(NAME cli_doctor_table COMMAND tureen doctor --color never)
  set_tests_properties(cli_doctor_table PROPERTIES PASS_REGULAR_EXPRESSION "\\| STATUS \\| CHECK +\\| DETAIL")
  if(NOT WIN32)
    # Exact exit codes from specs/product/DEVELOPER_EXPERIENCE.md#exit-codes.
    add_test(NAME cli_exit_codes COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/exit_codes.sh" $<TARGET_FILE:tureen>)
    add_test(NAME cli_migrate COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/migrate.py" $<TARGET_FILE:tureen>)
    if(TARGET tureen-opgen)
      add_test(NAME cli_migrate_port COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/migrate_port.py"
        $<TARGET_FILE:tureen> $<TARGET_FILE:tureen-opgen> "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CXX_COMPILER}")
    endif()
    add_test(NAME cli_create COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/create.sh" $<TARGET_FILE:tureen>)
    add_executable(test_device_lock tests/test_device_lock.cpp)
    add_test(NAME device_lock COMMAND test_device_lock)
    add_test(NAME cli_mcp COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/mcp.sh" $<TARGET_FILE:tureen>)
    add_test(NAME cli_ui COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/ui.py" $<TARGET_FILE:tureen>
      "${CMAKE_CURRENT_SOURCE_DIR}/..")
    if(TARGET tureen-release)
      add_test(NAME cli_store COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/store.sh" $<TARGET_FILE:tureen>
        $<TARGET_FILE:tureen-release>)
    endif()
    if(TARGET tureen-test-sidecar AND TUREEN_DIST)
      add_test(NAME cli_plugin COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/plugin.py"
        $<TARGET_FILE:tureen> $<TARGET_FILE:tureen-test-sidecar> "${CMAKE_CURRENT_SOURCE_DIR}/tests/sidecar")
    endif()
    if(TARGET tureen-dev-runtime AND TARGET tureen-example-hello-sidecar AND TUREEN_DIST)
      find_program(TUREEN_XVFB_RUN xvfb-run)
      find_program(TUREEN_DBUS_RUN_SESSION dbus-run-session)
      if(TUREEN_XVFB_RUN AND TUREEN_DBUS_RUN_SESSION AND NOT APPLE)
        add_test(NAME cli_plugin_example COMMAND ${TUREEN_DBUS_RUN_SESSION} -- ${TUREEN_XVFB_RUN} -a
          -s "-screen 0 1280x800x24" python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/plugin_example.py"
          $<TARGET_FILE:tureen> $<TARGET_FILE:tureen-dev-runtime> $<TARGET_FILE:tureen-example-hello-sidecar>
          "${CMAKE_CURRENT_SOURCE_DIR}/../examples/native-extensions/hello")
        add_test(NAME cli_plugin_dev_reload COMMAND ${TUREEN_DBUS_RUN_SESSION} -- ${TUREEN_XVFB_RUN} -a
          -s "-screen 0 1280x800x24" python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/plugin_dev_reload.py"
          $<TARGET_FILE:tureen> $<TARGET_FILE:tureen-dev-runtime> $<TARGET_FILE:tureen-test-sidecar>
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/sidecar")
        add_test(NAME cli_plugin_dev_origin COMMAND ${TUREEN_DBUS_RUN_SESSION} -- ${TUREEN_XVFB_RUN} -a
          -s "-screen 0 1280x800x24" python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/plugin_dev_origin.py"
          $<TARGET_FILE:tureen> $<TARGET_FILE:tureen-dev-runtime> $<TARGET_FILE:tureen-example-hello-sidecar>
          "${CMAKE_CURRENT_SOURCE_DIR}/../examples/native-extensions/hello")
      endif()
    endif()
  endif()
endif()

# ---- fuzzers ----
if(TUREEN_FUZZ)
  foreach(f json envelope scheme path policy pack mcp_frame source_map grants sidecar)
    add_executable(fuzz_${f} fuzz/fuzz_${f}.cpp)
    target_compile_options(fuzz_${f} PRIVATE -fsanitize=fuzzer)
    target_link_options(fuzz_${f} PRIVATE -fsanitize=fuzzer)
    target_link_libraries(fuzz_${f} PRIVATE tureen_core tureen_fake_pal tureen_pack)
    target_include_directories(fuzz_${f} PRIVATE tests)
  endforeach()
  if(TUREEN_DIST)
    add_executable(fuzz_worker fuzz/fuzz_worker.cpp ../cli/src/common.cpp ../cli/src/ui.cpp)
    target_compile_options(fuzz_worker PRIVATE -fsanitize=fuzzer)
    target_link_options(fuzz_worker PRIVATE -fsanitize=fuzzer)
    target_link_libraries(fuzz_worker PRIVATE tureen_dist)
  endif()
  add_executable(fuzz_replay fuzz/fuzz_replay.cpp ../cli/src/replay.cpp)
  target_compile_options(fuzz_replay PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_replay PRIVATE -fsanitize=fuzzer)
  target_link_libraries(fuzz_replay PRIVATE tureen_json)
  add_executable(fuzz_migrate fuzz/fuzz_migrate.cpp ../cli/src/migrate_source.cpp ../cli/src/migrate_tauri.cpp
    ../cli/src/migrate_shims.cpp)
  tureen_embed_dir(fuzz_migrate "${CMAKE_CURRENT_SOURCE_DIR}/../cli/shims/tauri/src" tureen_tauri_shims)
  tureen_embed_dir(fuzz_migrate "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/api/src" tureen_sdk_sources)
  target_compile_options(fuzz_migrate PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_migrate PRIVATE -fsanitize=fuzzer)
  target_link_libraries(fuzz_migrate PRIVATE tureen_json)
  target_include_directories(fuzz_migrate PRIVATE ../cli/src)
  add_executable(fuzz_session fuzz/fuzz_session.cpp)
  target_include_directories(fuzz_session PRIVATE ../cli/src)
  target_link_libraries(fuzz_session PRIVATE tureen_json)
  target_compile_options(fuzz_session PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_session PRIVATE -fsanitize=fuzzer)
  if(TARGET tureen_dist)
    add_executable(fuzz_distribution fuzz/fuzz_distribution.cpp ../cli/src/common.cpp ../cli/src/ui.cpp)
    target_link_libraries(fuzz_distribution PRIVATE tureen_dist)
    target_compile_options(fuzz_distribution PRIVATE -fsanitize=fuzzer)
    target_link_options(fuzz_distribution PRIVATE -fsanitize=fuzzer)
    target_compile_options(tureen_dist PRIVATE -fsanitize=fuzzer-no-link)
  endif()
  if(TUREEN_UPDATER AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET tureen_blake3 AND OpenSSL_FOUND)
    add_executable(fuzz_update fuzz/fuzz_update.cpp)
    target_link_libraries(fuzz_update PRIVATE tureen_std_modules tureen_fake_pal)
    target_compile_options(fuzz_update PRIVATE -fsanitize=fuzzer)
    target_link_options(fuzz_update PRIVATE -fsanitize=fuzzer)
  endif()
  # Module settings: the parser lives with the Phase 6 modules.
  add_executable(fuzz_modconfig fuzz/fuzz_modconfig.cpp)
  target_compile_options(fuzz_modconfig PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_modconfig PRIVATE -fsanitize=fuzzer)
  target_link_libraries(fuzz_modconfig PRIVATE tureen_std_modules tureen_fake_pal)
  target_compile_options(tureen_std_modules PRIVATE -fsanitize=fuzzer-no-link)
  target_compile_options(tureen_core PRIVATE -fsanitize=fuzzer-no-link)
  target_compile_options(tureen_json PRIVATE -fsanitize=fuzzer-no-link)
  target_compile_options(tureen_policy PRIVATE -fsanitize=fuzzer-no-link)
  target_compile_options(tureen_pack PRIVATE -fsanitize=fuzzer-no-link)
  add_executable(fuzz_mcp fuzz/fuzz_mcp.cpp)
  target_compile_options(fuzz_mcp PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_mcp PRIVATE -fsanitize=fuzzer)
  target_link_libraries(fuzz_mcp PRIVATE tureen_json)
endif()

# Linux development channel; never linked by the release runtime.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND (TARGET tureen OR TARGET tureen-dev-runtime OR TUREEN_FUZZ))
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SECRET IMPORTED_TARGET libsecret-1)
  pkg_check_modules(QR IMPORTED_TARGET qrcodegen)
  find_package(OpenSSL 3 COMPONENTS SSL Crypto)
  if(SECRET_FOUND AND OpenSSL_FOUND)
    add_library(tureen_pairing STATIC src/pairing/protocol.cpp src/pairing/offer.cpp src/pairing/channel.cpp)
    target_include_directories(tureen_pairing PUBLIC src/pairing)
    target_link_libraries(tureen_pairing PUBLIC tureen_json OpenSSL::SSL PkgConfig::SECRET)
    target_compile_definitions(tureen_pairing PUBLIC TUREEN_PAIRING)
    if(TARGET tureen AND QR_FOUND AND TARGET tureen_blake3)
      target_sources(tureen PRIVATE ../cli/src/pair.cpp)
      target_link_libraries(tureen PRIVATE tureen_pairing PkgConfig::QR tureen_pack tureen_blake3 Threads::Threads)
    endif()
    if(TARGET tureen-dev-runtime)
      target_sources(tureen-dev-runtime PRIVATE apps/devruntime/device.cpp)
      target_link_libraries(tureen-dev-runtime PRIVATE tureen_pairing tureen_pack)
    endif()
    if(TUREEN_TESTS)
      add_executable(test_pairing tests/test_pairing.cpp)
      target_link_libraries(test_pairing PRIVATE tureen_pairing)
      add_test(NAME pairing COMMAND test_pairing)
      if(TARGET tureen AND QR_FOUND AND TARGET tureen_blake3)
        add_test(NAME pairing_cli COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/pairing.sh" $<TARGET_FILE:tureen>)
      endif()
    endif()
    if(TUREEN_FUZZ)
      add_executable(fuzz_pairing fuzz/fuzz_pairing.cpp)
      target_compile_options(tureen_pairing PRIVATE -fsanitize=fuzzer-no-link)
      target_compile_options(fuzz_pairing PRIVATE -fsanitize=fuzzer)
      target_link_options(fuzz_pairing PRIVATE -fsanitize=fuzzer)
      target_link_libraries(fuzz_pairing PRIVATE tureen_pairing)
    endif()
  endif()
endif()
