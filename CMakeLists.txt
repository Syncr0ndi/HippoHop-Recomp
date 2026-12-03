cmake_minimum_required(VERSION 3.20)
project(hippohop_recomp C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Privacy: never embed the build machine's folders in binaries.
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=" "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=."
                      -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers)
endif()
if(MINGW)
  add_link_options(-static)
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

add_executable(hippo_boot_test src/app/boot_test.c)
target_link_libraries(hippo_boot_test PRIVATE hippo_win16)

# check the CPU helpers against the host processor
add_executable(hippo_alu_test src/test/alu_test.c)
target_link_libraries(hippo_alu_test PRIVATE hippo_x86)
