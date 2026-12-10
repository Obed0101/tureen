# Third-party C libraries for Phase 5, fetched at configure time with pinned
# hashes (same versions and archives as experiments E7 and E9):
#   zstd 1.5.7 (BSD-3-Clause or GPL-2.0; used under BSD)  asset and download compression
#   BLAKE3 1.8.9 (CC0-1.0 or Apache-2.0 or Apache-2.0 WITH LLVM-exception)  content hashes
# Offline builds can pass -DFETCHCONTENT_SOURCE_DIR_ZSTD=<dir> and
# -DFETCHCONTENT_SOURCE_DIR_BLAKE3=<dir>.
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

FetchContent_Declare(zstd
  URL https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
  URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
  SOURCE_SUBDIR tureen-no-cmake)  # populate only: no add_subdirectory
FetchContent_Declare(blake3
  URL https://github.com/BLAKE3-team/BLAKE3/archive/refs/tags/1.8.9.tar.gz
  URL_HASH SHA256=e5c4e4cc0cf38530aa34ed9db3579e0bcfb8a130029f724196a7e8ec9be69748
  SOURCE_SUBDIR tureen-no-cmake)

function(tureen_quiet target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /w)
  else()
    target_compile_options(${target} PRIVATE -w)
  endif()
endfunction()

# zstd: the size-optimized decoder for the runtime (E7), and the full
# library (compression level 19) for the CLI and tureen-release.
function(tureen_zstd)
  FetchContent_MakeAvailable(zstd)
  set(Z "${zstd_SOURCE_DIR}/lib")
  file(GLOB common_c "${Z}/common/*.c")
  file(GLOB decompress_c "${Z}/decompress/*.c")
  file(GLOB compress_c "${Z}/compress/*.c")
  add_library(tureen_zstd_dec STATIC ${common_c} ${decompress_c})
  target_include_directories(tureen_zstd_dec SYSTEM PUBLIC "${Z}")
  target_compile_definitions(tureen_zstd_dec PRIVATE ZSTD_DISABLE_ASM ZSTD_LEGACY_SUPPORT=0
    HUF_FORCE_DECOMPRESS_X1 ZSTD_FORCE_DECOMPRESS_SEQUENCES_SHORT ZSTD_NO_INLINE ZSTD_STRIP_ERROR_STRINGS)
  tureen_quiet(tureen_zstd_dec)
  add_library(tureen_zstd STATIC ${common_c} ${decompress_c} ${compress_c})
  target_include_directories(tureen_zstd SYSTEM PUBLIC "${Z}")
  target_compile_definitions(tureen_zstd PRIVATE ZSTD_DISABLE_ASM ZSTD_LEGACY_SUPPORT=0)
  tureen_quiet(tureen_zstd)
endfunction()

# BLAKE3: the official C code, portable implementation only (no SIMD
# assembly), which is enough for runtime-sized files.
function(tureen_blake3)
  FetchContent_MakeAvailable(blake3)
  set(B "${blake3_SOURCE_DIR}/c")
  add_library(tureen_blake3 STATIC "${B}/blake3.c" "${B}/blake3_dispatch.c" "${B}/blake3_portable.c")
  target_include_directories(tureen_blake3 SYSTEM PUBLIC "${B}")
  target_compile_definitions(tureen_blake3 PRIVATE BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2
    BLAKE3_NO_AVX512 BLAKE3_USE_NEON=0)
  tureen_quiet(tureen_blake3)
endfunction()
