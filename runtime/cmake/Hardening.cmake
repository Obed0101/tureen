# Layer 0 of the C++ safety profile (specs/security/CPP_SAFETY_PROFILE.md).
# Included from CMakeLists.txt for non-MSVC front ends. The flag list is in
# hardening.flags. A flag group is applied only if the compiler accepts all of
# it. Every decision is added to TUREEN_HARDENING_REPORT, which CMakeLists.txt
# writes to tureen-hardening.txt for ci/check_hardening.py. A flag that is not
# available is listed, never skipped silently.
include(CheckCXXSourceCompiles)

# Sanitizer builds keep their own flags: no trapping subset, no FORTIFY.
set(_tureen_conflict OFF)
if(TUREEN_SANITIZE OR TUREEN_FUZZ OR TUREEN_TSAN)
  set(_tureen_conflict ON)
endif()

# The standard library, not the compiler ID, decides library hardening.
check_cxx_source_compiles("#include <cstddef>\n#if !defined(_LIBCPP_VERSION)\n#error not libc++\n#endif\nint main() { return 0; }\n"
  TUREEN_STDLIB_LIBCXX)
check_cxx_source_compiles("#include <cstddef>\n#if !defined(__GLIBCXX__)\n#error not libstdc++\n#endif\nint main() { return 0; }\n"
  TUREEN_STDLIB_LIBSTDCXX)

file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/hardening.flags" _tureen_lines)
foreach(_line IN LISTS _tureen_lines)
  if(_line MATCHES "^flag +(always|trap) +(.+)$")
    set(_class "${CMAKE_MATCH_1}")
    set(_flags "${CMAKE_MATCH_2}")
    if(_class STREQUAL "trap" AND _tureen_conflict)
      list(APPEND TUREEN_HARDENING_REPORT "skipped flag ${_flags} (sanitizer build)")
    else()
      # Compile and link a tiny program with the whole group. A warning about
      # an unknown or unsupported option counts as a refusal.
      string(MAKE_C_IDENTIFIER "TUREEN_HAVE_${_flags}" _var)
      set(CMAKE_REQUIRED_FLAGS "${_flags}")
      check_cxx_source_compiles("int main() { return 0; }\n" ${_var}
        FAIL_REGEX "error:" "warning:" "unrecognized" "unknown argument" "unsupported" "not supported"
                   "unused during compilation" "cannot be specified")
      # On Darwin an accepted return-address signing flag can still be
      # incompatible with the system unwinder. Exercise a real catch across
      # frames on native builds; never try to run a cross-built executable.
      if(${_var} AND APPLE AND NOT CMAKE_CROSSCOMPILING AND _flags MATCHES "^-mbranch-protection=")
        include(CheckCXXSourceRuns)
        check_cxx_source_runs([=[
          #include <stdexcept>
          [[gnu::noinline]] void fail() { throw std::runtime_error("probe"); }
          int main() {
            try { fail(); } catch (const std::exception &) { return 0; }
            return 1;
          }
        ]=] TUREEN_BRANCH_PROTECTION_UNWINDS)
        if(NOT TUREEN_BRANCH_PROTECTION_UNWINDS)
          message(STATUS "${_flags} failed the exception unwinding probe")
          set(${_var} OFF)
        endif()
      endif()
      unset(CMAKE_REQUIRED_FLAGS)
      if(${_var})
        separate_arguments(_list UNIX_COMMAND "${_flags}")
        add_compile_options(${_list})
        list(APPEND TUREEN_HARDENING_REPORT "applied flag ${_flags}")
      else()
        list(APPEND TUREEN_HARDENING_REPORT "unavailable flag ${_flags}")
      endif()
    endif()
  elseif(_line MATCHES "^define +(libcxx|libstdcxx) +(.+)$")
    set(_stdlib "${CMAKE_MATCH_1}")
    set(_macro "${CMAKE_MATCH_2}")
    string(TOUPPER "${_stdlib}" _stdlib_upper)
    if(TUREEN_STDLIB_${_stdlib_upper})
      add_compile_definitions(${_macro})
      list(APPEND TUREEN_HARDENING_REPORT "applied define ${_macro}")
    else()
      list(APPEND TUREEN_HARDENING_REPORT "skipped define ${_macro} (standard library is not ${_stdlib})")
    endif()
  endif()
endforeach()

# FORTIFY_SOURCE needs optimization. With no build type, apply it only when the
# flags already optimize, so a plain build does not print a glibc warning.
set(_fortify OFF)
if(NOT _tureen_conflict)
  if(CMAKE_BUILD_TYPE MATCHES "Rel")
    set(_fortify ON)
  elseif(NOT CMAKE_BUILD_TYPE AND CMAKE_CXX_FLAGS MATCHES "-O[1-3s]")
    set(_fortify ON)
  endif()
endif()
if(_fortify)
  if(ANDROID)
    # The NDK adds level 2 in its release flags after directory definitions.
    # Set the final value in the options that follow those flags.
    add_compile_options("SHELL:-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3")
  else()
    add_compile_definitions(_FORTIFY_SOURCE=3)
  endif()
  list(APPEND TUREEN_HARDENING_REPORT "applied define _FORTIFY_SOURCE=3")
else()
  list(APPEND TUREEN_HARDENING_REPORT "skipped define _FORTIFY_SOURCE=3 (needs optimization and no sanitizer)")
endif()
