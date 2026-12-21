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

# --- Source layers (see docs/architecture.md). Globs, so new files need no CMake edit (re-run cmake). ---
#   mod/core      pure C++17, no Windows headers: unit-tested on any OS
#   mod/platform  Windows plumbing: hooks, log, guarded memory access, signature scan, crash reports
#   mod/game      DarkSoulsII.exe 1.03 symbols and structure layout
#   mod/steam     Steam interfaces through the game's own steam_api64.dll
#   mod/features  what the mod does: save redirect, server block, mod compatibility, sessions, ...
file(GLOB KINDRED_CORE_SOURCES CONFIGURE_DEPENDS mod/core/*.cpp)
file(GLOB KINDRED_DLL_SOURCES CONFIGURE_DEPENDS
  mod/*.cpp mod/platform/*.cpp mod/game/*.cpp mod/steam/*.cpp mod/features/*.cpp)

# Pure logic, shared by the DLL and the unit tests.
add_library(kindred_core STATIC ${KINDRED_CORE_SOURCES})
target_include_directories(kindred_core PUBLIC mod)

# --- kindred.dll: runs inside the game ---
add_library(kindred SHARED ${KINDRED_DLL_SOURCES})
target_compile_definitions(kindred PRIVATE ${KINDRED_DEFS})
target_link_libraries(kindred PRIVATE kindred_core minhook ws2_32)
set_target_properties(kindred PROPERTIES PREFIX "" OUTPUT_NAME "kindred")

# --- kindred_launcher.exe ---
add_executable(kindred_launcher WIN32 launcher/launcher.cpp)
target_compile_definitions(kindred_launcher PRIVATE ${KINDRED_DEFS})

if(MINGW)
  target_link_options(kindred PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--exclude-all-symbols)
  target_link_options(kindred_launcher PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

# --- Tests (not part of the mod) ---
option(KINDRED_TESTS "Build unit tests and the end-to-end stand-in game" ON)
if(KINDRED_TESTS)
  enable_testing()
  file(GLOB KINDRED_TEST_SOURCES CONFIGURE_DEPENDS tests/test_*.cpp)
  add_executable(kindred_tests ${KINDRED_TEST_SOURCES})
  target_include_directories(kindred_tests PRIVATE tests)
  target_link_libraries(kindred_tests PRIVATE kindred_core)
  if(MINGW)
    target_link_options(kindred_tests PRIVATE -static -static-libgcc -static-libstdc++)
  endif()
  add_test(NAME kindred_tests COMMAND kindred_tests)

  # Windows plumbing against the real OS: guard containment of real faults, signature scan, game thread
  # queue, feature registry, crash dumps (tests/platform/, its own main with child-process modes).
  # MinGW only for now: the tests plant exact machine code with GCC inline assembly (MSVC x64 has none).
  if(WIN32 AND MINGW)
    file(GLOB KINDRED_PLATFORM_TEST_SOURCES CONFIGURE_DEPENDS tests/platform/*.cpp)
    file(GLOB KINDRED_PLATFORM_SOURCES CONFIGURE_DEPENDS mod/platform/*.cpp mod/game/*.cpp)
    add_executable(kindred_platform_tests ${KINDRED_PLATFORM_TEST_SOURCES} ${KINDRED_PLATFORM_SOURCES}
                   mod/features/feature.cpp)
    target_include_directories(kindred_platform_tests PRIVATE tests mod)
    target_compile_definitions(kindred_platform_tests PRIVATE ${KINDRED_DEFS})
    target_link_libraries(kindred_platform_tests PRIVATE minhook)
    if(MINGW)
      target_link_options(kindred_platform_tests PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    add_test(NAME kindred_platform_tests COMMAND kindred_platform_tests)
  endif()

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
