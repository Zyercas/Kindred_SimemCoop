cmake_minimum_required(VERSION 3.16)
cmake_policy(SET CMP0091 NEW)
project(kindred LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # no VC++ redistributable needed

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Build for x64: Dark Souls II: Scholar of the First Sin is a 64-bit game.")
endif()

# --- MinHook (BSD-2-Clause) ---
add_library(minhook STATIC
  third_party/minhook/src/buffer.c
  third_party/minhook/src/hook.c
  third_party/minhook/src/trampoline.c
  third_party/minhook/src/hde/hde64.c
  third_party/minhook/src/hde/hde32.c)
target_include_directories(minhook PUBLIC third_party/minhook/include)

set(KINDRED_DEFS UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601)

# --- kindred.dll: runs inside the game ---
add_library(kindred SHARED
  mod/compat.cpp
  mod/config.cpp
  mod/crash.cpp
  mod/dllmain.cpp
  mod/events.cpp
  mod/game.cpp
  mod/heapwatch.cpp
  mod/hooks.cpp
  mod/log.cpp
  mod/net_block.cpp
  mod/notice.cpp
  mod/observe.cpp
  mod/travel.cpp
  mod/protocol.cpp
  mod/rules.cpp
  mod/save_redirect.cpp
  mod/session.cpp
  mod/steam.cpp)
target_compile_definitions(kindred PRIVATE ${KINDRED_DEFS})
target_link_libraries(kindred PRIVATE minhook ws2_32 bcrypt gdi32)
set_target_properties(kindred PROPERTIES PREFIX "" OUTPUT_NAME "kindred")
if(NOT MSVC)
  target_compile_options(kindred PRIVATE -Wall -Wextra)
endif()

# --- kindred_launcher.exe ---
add_executable(kindred_launcher WIN32 launcher/launcher.cpp)
target_compile_definitions(kindred_launcher PRIVATE ${KINDRED_DEFS})

if(MINGW)
  target_link_options(kindred PRIVATE -static -static-libgcc -static-libstdc++)
  target_link_options(kindred_launcher PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

# --- Tests (not part of the mod) ---
option(KINDRED_TESTS "Build unit tests and the end-to-end stand-in game" ON)
if(KINDRED_TESTS)
  enable_testing()
  add_executable(kindred_tests tests/test_rules.cpp mod/rules.cpp)
  add_executable(kindred_test_protocol tests/test_protocol.cpp mod/protocol.cpp)
  add_executable(kindred_test_progress tests/test_progress.cpp mod/progress.cpp)
  foreach(test kindred_tests kindred_test_protocol kindred_test_progress)
    target_include_directories(${test} PRIVATE mod)
    if(MINGW)
      target_link_options(${test} PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    if(NOT MSVC)
      target_compile_options(${test} PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME ${test} COMMAND ${test})
  endforeach()

  # build/e2e/ gets the launcher, the DLL and a stand-in "DarkSoulsII.exe" that writes a save and looks up
  # the official servers. Run e2e\kindred_launcher.exe and read e2e\fake_game_result.txt (see README.md).
  set(E2E_DIR ${CMAKE_BINARY_DIR}/e2e)
  add_executable(kindred_fake_game tests/fake_game.cpp)
  target_compile_definitions(kindred_fake_game PRIVATE ${KINDRED_DEFS})
  target_link_libraries(kindred_fake_game PRIVATE ws2_32)
  set_target_properties(kindred_fake_game PROPERTIES OUTPUT_NAME DarkSoulsII
                        RUNTIME_OUTPUT_DIRECTORY $<1:${E2E_DIR}>)  # $<1:> = no per-config subfolder
  if(MINGW)
    target_link_options(kindred_fake_game PRIVATE -municode -static -static-libgcc -static-libstdc++)
  endif()
  add_dependencies(kindred_fake_game kindred kindred_launcher)
  add_custom_command(TARGET kindred_fake_game POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${E2E_DIR}/kindred
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:kindred_launcher> ${E2E_DIR}/
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:kindred> ${E2E_DIR}/kindred/)
endif()

# --- `cmake --install` produces the folder layout that goes into Game\ ---
install(TARGETS kindred_launcher RUNTIME DESTINATION .)
install(TARGETS kindred RUNTIME DESTINATION kindred LIBRARY DESTINATION kindred)
install(FILES config/kindred.ini DESTINATION kindred)
install(FILES third_party/minhook/LICENSE.txt DESTINATION kindred RENAME MinHook-LICENSE.txt)
