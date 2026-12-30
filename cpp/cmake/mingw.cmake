# Compiles for Windows on Linux: cmake -DCMAKE_TOOLCHAIN_FILE=cmake/mingw.cmake …
# The UCRT variant, whose C runtime is part of Windows 10 and later (Debian: g++-mingw-w64-ucrt64).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_SYSTEM_VERSION 10.0)
set(TOOL x86_64-w64-mingw32ucrt)
set(CMAKE_C_COMPILER ${TOOL}-gcc)
set(CMAKE_CXX_COMPILER ${TOOL}-g++)
set(CMAKE_RC_COMPILER ${TOOL}-windres)
set(CMAKE_FIND_ROOT_PATH /usr/${TOOL})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
# No libstdc++ or libwinpthread DLL to ship.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
add_compile_definitions(_WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006 WINVER=0x0A00)
