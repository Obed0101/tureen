# Cross-compiling for Windows x64 with the MSVC ABI (ADR 0004): clang-cl and
# lld-link against Microsoft's headers and libraries. The caller puts
# clang-cl, lld-link, llvm-lib and llvm-rc on PATH and sets the INCLUDE and
# LIB environment variables (ci/windows-cross.sh does both).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_C_COMPILER clang-cl)
set(CMAKE_CXX_COMPILER clang-cl)
set(CMAKE_LINKER lld-link)
set(CMAKE_AR llvm-lib)
set(CMAKE_RC_COMPILER llvm-rc)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# No mt.exe on Linux: do not generate side-by-side manifests.
set(CMAKE_EXE_LINKER_FLAGS_INIT "/MANIFEST:NO")
set(CMAKE_CROSSCOMPILING_EMULATOR wine)
