set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-w64-mingw32-clang)
set(CMAKE_CXX_COMPILER aarch64-w64-mingw32-clang++)
set(CMAKE_RC_COMPILER aarch64-w64-mingw32-windres)
set(CMAKE_AR aarch64-w64-mingw32-llvm-ar)
set(CMAKE_RANLIB aarch64-w64-mingw32-llvm-ranlib)
set(CMAKE_STRIP aarch64-w64-mingw32-llvm-strip)

set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
