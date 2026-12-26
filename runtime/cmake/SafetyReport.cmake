# Layer 1 diagnostics. Keep collecting all findings during migration; the
# report parser gates them separately from ordinary compiler warnings.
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
    string(REGEX REPLACE "^-W" "" warning_name "${_w}")
    add_compile_options(${_w} "-Wno-error=${warning_name}")
    list(APPEND TUREEN_HARDENING_REPORT "reporting warning ${_w}")
  else()
    list(APPEND TUREEN_HARDENING_REPORT "unavailable warning ${_w}")
  endif()
endforeach()
