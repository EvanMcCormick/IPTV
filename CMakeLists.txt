cmake_minimum_required(VERSION 3.25)
project(IPTVViewer VERSION 1.0.2 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # static CRT: no VC++ redist needed

set(DEPS ${CMAKE_SOURCE_DIR}/deps)
if(NOT EXISTS ${DEPS}/vlc/sdk/include/vlc/vlc.h)
  message(FATAL_ERROR "Dependencies missing: run scripts\\fetch-deps.ps1 first")
endif()

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
add_compile_options(/W4 /utf-8 /permissive- /wd4100)

# --- miniz (C) -------------------------------------------------------------
add_library(miniz STATIC ${DEPS}/miniz/miniz.c)
target_include_directories(miniz PUBLIC ${DEPS}/miniz)
target_compile_options(miniz PRIVATE /W0)

# --- core (no UI) ----------------------------------------------------------
add_library(iptvcore STATIC
  src/core/util.cpp
  src/core/http.cpp
  src/core/catalog.cpp
  src/core/scanner.cpp
  src/core/epg.cpp
  src/core/settings.cpp)
target_include_directories(iptvcore PUBLIC src/core ${DEPS}/json)
target_link_libraries(iptvcore PUBLIC miniz winhttp xmllite shlwapi shell32 ole32)

option(IPTV_BUILD_APP "Build the GUI app" ON)
if(IPTV_BUILD_APP)
# --- app -------------------------------------------------------------------
add_library(libvlc SHARED IMPORTED)
set_target_properties(libvlc PROPERTIES
  IMPORTED_IMPLIB ${DEPS}/vlc/sdk/lib/libvlc.lib
  IMPORTED_LOCATION ${DEPS}/vlc/libvlc.dll
  INTERFACE_INCLUDE_DIRECTORIES ${DEPS}/vlc/sdk/include)

add_executable(IPTVViewer WIN32
  src/app/main.cpp
  src/app/player.cpp
  src/app/main_window.cpp
  src/app/guide_window.cpp
  src/app/app.rc
  src/app/app.manifest)
target_include_directories(IPTVViewer PRIVATE src/app)
target_link_libraries(IPTVViewer PRIVATE iptvcore libvlc comctl32 dbghelp uxtheme gdi32 comdlg32)

# Runtime: libVLC + plugins next to the exe; the EPG grabber under epg\ (staged by package.ps1).
add_custom_command(TARGET IPTVViewer POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DEPS}/vlc/libvlc.dll ${DEPS}/vlc/libvlccore.dll $<TARGET_FILE_DIR:IPTVViewer>
  COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${DEPS}/vlc/plugins $<TARGET_FILE_DIR:IPTVViewer>/plugins
  VERBATIM)
endif()

# --- tests -----------------------------------------------------------------
enable_testing()
add_executable(iptv_tests tests/tests.cpp)
target_link_libraries(iptv_tests PRIVATE iptvcore ws2_32)
add_test(NAME iptv_tests COMMAND iptv_tests)
