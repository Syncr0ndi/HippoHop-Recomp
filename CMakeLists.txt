cmake_minimum_required(VERSION 3.20)
project(hippohop_recomp C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Privacy: never embed the build machine's folders in binaries (SDL included).
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=" "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=."
                      "-ffile-prefix-map=${CMAKE_BINARY_DIR}/=" "-ffile-prefix-map=${CMAKE_BINARY_DIR}=.")
endif()
if(MINGW)
  add_link_options(-static)
endif()

# SDL2, fetched and built statically (window, input, audio)
option(HIPPO_BUILD_APP "Build the SDL2 game executable" ON)
if(HIPPO_BUILD_APP)
  include(FetchContent)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST OFF CACHE BOOL "" FORCE)
  set(SDL2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL2
    URL https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz
    URL_HASH SHA256=24b574f71c87a763f50704bbb630cbe38298d544a1f890f099a4696b1d6beba4)
  FetchContent_MakeAvailable(SDL2)
endif()

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers)
endif()

# CPU runtime (no game code)
add_library(hippo_x86 STATIC
  src/runtime/x86.c src/runtime/x86_interp.c src/runtime/x87.c
  src/runtime/iso9660.c src/runtime/u8file.c src/runtime/png_write.c)
target_include_directories(hippo_x86 PUBLIC src/runtime)

# Windows 3.1 environment (no game code)
add_library(hippo_win16 STATIC
  src/win16/win16.c src/win16/ne_load.c src/win16/w16_mem.c src/win16/dos.c src/win16/api_names.c
  src/win16/api_kernel.c src/win16/api_user.c src/win16/api_gdi.c src/win16/api_mmsystem.c
  src/win16/api_misc.c src/win16/host_win.c)
target_include_directories(hippo_win16 PUBLIC src/win16)
target_link_libraries(hippo_win16 PUBLIC hippo_x86 winmm)

# TinyCC (LGPL-2.1) as a library: compiles the recompiled game code on the player's machine at run
# time. Built as a separate, unmodified libtcc.dll (dynamic linking keeps LGPL compliance simple:
# players can replace the DLL with their own build of TinyCC).
include(FetchContent)
FetchContent_Declare(tinycc
  URL https://github.com/TinyCC/tinycc/archive/0f004a0883c640528d69a006706f867d56c809e5.tar.gz
  URL_HASH SHA256=2a45db856c2123519c4ac95b2fdfeacff14d1c585c4d53834c2df74431a26f6d
  SOURCE_SUBDIR _none)
FetchContent_MakeAvailable(tinycc)
set(TCC_GEN ${CMAKE_BINARY_DIR}/tcc_gen)
file(MAKE_DIRECTORY ${TCC_GEN})
file(WRITE ${TCC_GEN}/config.h "#define TCC_VERSION \"0.9.28rc\"
#define CONFIG_TCC_PREDEFS 1
")
add_executable(tcc_c2str ${tinycc_SOURCE_DIR}/conftest.c)
target_compile_definitions(tcc_c2str PRIVATE C2STR)
target_compile_options(tcc_c2str PRIVATE -w)
add_custom_command(OUTPUT ${TCC_GEN}/tccdefs_.h
  COMMAND tcc_c2str ${tinycc_SOURCE_DIR}/include/tccdefs.h ${TCC_GEN}/tccdefs_.h
  DEPENDS tcc_c2str ${tinycc_SOURCE_DIR}/include/tccdefs.h)
add_library(libtcc SHARED ${tinycc_SOURCE_DIR}/libtcc.c ${TCC_GEN}/tccdefs_.h)
set_target_properties(libtcc PROPERTIES PREFIX "" OUTPUT_NAME libtcc)
target_compile_definitions(libtcc PRIVATE TCC_TARGET_PE TCC_TARGET_X86_64 ONE_SOURCE=1 LIBTCC_AS_DLL)
target_include_directories(libtcc PRIVATE ${TCC_GEN} ${tinycc_SOURCE_DIR})
target_include_directories(libtcc INTERFACE ${tinycc_SOURCE_DIR})
target_compile_options(libtcc PRIVATE -w)
if(MINGW)
  target_link_options(libtcc PRIVATE -static -s)
endif()

# Recompiler: code map (addresses only) + run-time code generator + in-memory compile
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/x86_header_text.c
  COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_SOURCE_DIR}/src/runtime/x86.h -DOUT=${CMAKE_BINARY_DIR}/x86_header_text.c
          -DNAME=x86_header_text -P ${CMAKE_SOURCE_DIR}/cmake/embed_text.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/src/runtime/x86.h ${CMAKE_SOURCE_DIR}/cmake/embed_text.cmake)
add_library(hippo_recomp STATIC src/recomp/x86gen.c src/recomp/recomp.c src/recomp/hippo_map.c
  ${CMAKE_BINARY_DIR}/x86_header_text.c)
target_include_directories(hippo_recomp PUBLIC src/recomp)
target_link_libraries(hippo_recomp PUBLIC hippo_win16 libtcc)

add_executable(hippo_boot_test src/app/boot_test.c)
target_link_libraries(hippo_boot_test PRIVATE hippo_win16 hippo_recomp)

# check the CPU helpers against the host processor
add_executable(hippo_alu_test src/test/alu_test.c)
target_link_libraries(hippo_alu_test PRIVATE hippo_x86)

# The game. Contains no game code: on first run it copies the game's files from the player's
# own disc image to assets/hippohop next to the exe.
if(HIPPO_BUILD_APP)
  enable_language(RC)
  add_executable(hippohop WIN32 src/app/main.c src/app/config.c src/app/setup.c src/app/launcher_win.c res/hippohop.rc)
  target_link_libraries(hippohop PRIVATE hippo_win16 hippo_recomp SDL2::SDL2-static)
  if(WIN32)
    target_link_libraries(hippohop PRIVATE comdlg32 dwmapi)
  endif()
  if(MINGW)
    target_link_options(hippohop PRIVATE -s)
  endif()
endif()
