# Layer 1 of the C++ safety profile, report only (stage 1). Included when
# TUREEN_SAFETY_REPORT is ON. These are warnings, never errors: the options
# below never add -Werror and findings must not fail the build.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  list(APPEND TUREEN_HARDENING_REPORT "unavailable safety-warnings (compiler is not Clang)")
  return()
endif()
include(CheckCXXCompilerFlag)
foreach(_w -Wunsafe-buffer-usage -Wthread-safety -Wdangling -Wreturn-stack-address
           -Wlifetime-safety-permissive)
  string(MAKE_C_IDENTIFIER "TUREEN_HAVE_${_w}" _var)
  check_cxx_compiler_flag("${_w}" ${_var})
  if(${_var})
    add_compile_options(${_w})
    list(APPEND TUREEN_HARDENING_REPORT "reporting warning ${_w}")
  else()
    list(APPEND TUREEN_HARDENING_REPORT "unavailable warning ${_w}")
  endif()
endforeach()
