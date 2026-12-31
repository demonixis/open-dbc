# Cross-compiles Windows executables from macOS or Linux with llvm-mingw (clang, lld, mingw-w64 UCRT).
# https://github.com/mstorsjo/llvm-mingw - set LLVM_MINGW_ROOT to the extracted release or put its bin on PATH.
set(CMAKE_SYSTEM_NAME Windows)

# Host flags such as Homebrew's -L/-I paths do not apply to Windows targets.
foreach(opendbc_host_flags CFLAGS CXXFLAGS CPPFLAGS LDFLAGS)
    unset(ENV{${opendbc_host_flags}})
endforeach()

set(OPENDBC_WINDOWS_ARCH "x86_64" CACHE STRING "Windows target architecture (x86_64 or aarch64)")
set_property(CACHE OPENDBC_WINDOWS_ARCH PROPERTY STRINGS x86_64 aarch64)
set(CMAKE_SYSTEM_PROCESSOR ${OPENDBC_WINDOWS_ARCH})
# try_compile projects read the toolchain again; forward the selection and the toolchain root.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES OPENDBC_WINDOWS_ARCH LLVM_MINGW_ROOT)

if(NOT LLVM_MINGW_ROOT AND DEFINED ENV{LLVM_MINGW_ROOT})
    set(LLVM_MINGW_ROOT "$ENV{LLVM_MINGW_ROOT}")
endif()
set(opendbc_mingw_triple "${OPENDBC_WINDOWS_ARCH}-w64-mingw32")
set(opendbc_mingw_hints)
if(LLVM_MINGW_ROOT)
    list(APPEND opendbc_mingw_hints "${LLVM_MINGW_ROOT}/bin")
endif()

find_program(OPENDBC_MINGW_CC ${opendbc_mingw_triple}-clang HINTS ${opendbc_mingw_hints})
find_program(OPENDBC_MINGW_CXX ${opendbc_mingw_triple}-clang++ HINTS ${opendbc_mingw_hints})
find_program(OPENDBC_MINGW_RC ${opendbc_mingw_triple}-windres HINTS ${opendbc_mingw_hints})
if(NOT OPENDBC_MINGW_CC OR NOT OPENDBC_MINGW_CXX OR NOT OPENDBC_MINGW_RC)
    message(FATAL_ERROR "Cannot find the llvm-mingw ${opendbc_mingw_triple} tools. Set LLVM_MINGW_ROOT to the extracted "
                        "llvm-mingw release or add its bin directory to PATH.")
endif()
set(CMAKE_C_COMPILER "${OPENDBC_MINGW_CC}")
set(CMAKE_CXX_COMPILER "${OPENDBC_MINGW_CXX}")
set(CMAKE_RC_COMPILER "${OPENDBC_MINGW_RC}")

get_filename_component(opendbc_mingw_bin "${OPENDBC_MINGW_CC}" DIRECTORY)
set(CMAKE_FIND_ROOT_PATH "${opendbc_mingw_bin}/../${opendbc_mingw_triple}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# The project uses no C++20 modules; skipping the clang-scan-deps pass also keeps it out of the toolchain needs.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Ship self-contained binaries: link libc++, libunwind and winpthreads statically. The UCRT is part of Windows 10+.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static")
