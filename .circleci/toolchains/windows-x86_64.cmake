set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER x86_64-w64-mingw32-clang)
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-clang++)
set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
set(CMAKE_AR x86_64-w64-mingw32-llvm-ar)
set(CMAKE_RANLIB x86_64-w64-mingw32-llvm-ranlib)
set(CMAKE_STRIP x86_64-w64-mingw32-llvm-strip)

set(CMAKE_EXE_LINKER_FLAGS_INIT "-static")
