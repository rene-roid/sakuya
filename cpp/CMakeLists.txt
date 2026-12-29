cmake_minimum_required(VERSION 3.25)

# The root package.json is the one source of truth for the version, as it is for the web app.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../package.json" SAKUYA_PACKAGE_JSON)
string(JSON SAKUYA_VERSION GET "${SAKUYA_PACKAGE_JSON}" version)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../package.json")

# Otherwise it only runs on the version of macOS it was built on.
set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0 CACHE STRING "Oldest macOS it runs on")

project(sakuya VERSION ${SAKUYA_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(SAKUYA_WEB_DIST "${CMAKE_CURRENT_SOURCE_DIR}/../apps/web/dist" CACHE PATH "Built web UI to put inside the executable")
option(SAKUYA_EMBED_WEB "Put the web UI inside the executable" ON)

include(cmake/deps.cmake)

# --- Web UI, compiled in --------------------------------------------------------------------------
if(CMAKE_CROSSCOMPILING)
  # It runs on this machine, not on the one we build for.
  find_program(HOST_CXX NAMES c++ g++ clang++ REQUIRED)
  set(EMBED_WEB "${CMAKE_CURRENT_BINARY_DIR}/embed_web")
  add_custom_command(OUTPUT "${EMBED_WEB}"
    COMMAND ${HOST_CXX} -std=c++20 -O1 -o "${EMBED_WEB}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_web.cpp"
    DEPENDS tools/embed_web.cpp VERBATIM)
else()
  add_executable(embed_web tools/embed_web.cpp)
  set(EMBED_WEB "$<TARGET_FILE:embed_web>")
endif()
set(WEB_CPP "${CMAKE_CURRENT_BINARY_DIR}/web_assets.cpp")
if(SAKUYA_EMBED_WEB AND EXISTS "${SAKUYA_WEB_DIST}/index.html")
  file(GLOB_RECURSE WEB_FILES CONFIGURE_DEPENDS "${SAKUYA_WEB_DIST}/*")
  set(WEB_ARG "${SAKUYA_WEB_DIST}")
else()
  if(SAKUYA_EMBED_WEB)
    message(WARNING "No web UI at ${SAKUYA_WEB_DIST}: run `bun run build` first, or the server answers the API only.")
  endif()
  set(WEB_FILES "")
  set(WEB_ARG "-")
endif()
add_custom_command(
  OUTPUT "${WEB_CPP}"
  COMMAND ${CMAKE_COMMAND} -DWEB_DIST=${WEB_ARG} -DOUT=${WEB_CPP} -DEMBED=${EMBED_WEB}
          -DWORK=${CMAKE_CURRENT_BINARY_DIR}/web -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web.cmake"
  DEPENDS ${EMBED_WEB} ${WEB_FILES} cmake/embed_web.cmake
  VERBATIM)

# --- Server ---------------------------------------------------------------------------------------
set(BASE_NAMES crypto json lock paths process util)
# What the desktop app needs too, which links none of the big libraries.
list(TRANSFORM BASE_NAMES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/src/core/" OUTPUT_VARIABLE BASE_SOURCES)
list(TRANSFORM BASE_SOURCES APPEND .cpp)
add_library(sakuya_base STATIC ${BASE_SOURCES})
target_include_directories(sakuya_base PUBLIC src)
target_compile_definitions(sakuya_base PUBLIC SAKUYA_VERSION="${SAKUYA_VERSION}")
target_link_libraries(sakuya_base PUBLIC json Threads::Threads ${CMAKE_DL_LIBS})

file(GLOB_RECURSE SAKUYA_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(REMOVE_ITEM SAKUYA_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp" ${BASE_SOURCES})

# A library, so the tests link the same code the executable runs.
add_library(sakuya_core STATIC ${SAKUYA_SOURCES} "${WEB_CPP}")
target_precompile_headers(sakuya_core PRIVATE src/pch.hpp)
target_link_libraries(sakuya_core PUBLIC sakuya_base sqlite httplib vips onnxruntime)

foreach(LIB sakuya_base sakuya_core)
  if(MSVC)
    target_compile_options(${LIB} PUBLIC /utf-8 /permissive- /EHsc /bigobj)
  else()
    target_compile_options(${LIB} PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
      # GCC 15 raises both on any std::variant that holds a vector or a string.
      target_compile_options(${LIB} PRIVATE -Wno-free-nonheap-object -Wno-maybe-uninitialized)
    endif()
  endif()
endforeach()
if(WIN32)
  target_compile_definitions(sakuya_base PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
  target_link_libraries(sakuya_base PUBLIC ws2_32 shell32 ole32)
endif()

add_executable(sakuya src/main.cpp)
target_link_libraries(sakuya PRIVATE sakuya_core)

# The shared libraries sit in lib/ next to the executable, on every platform but Windows, which only
# looks beside it.
if(APPLE)
  set_target_properties(sakuya PROPERTIES BUILD_RPATH "@executable_path/lib" INSTALL_RPATH "@executable_path/lib" BUILD_WITH_INSTALL_RPATH ON)
elseif(UNIX)
  set_target_properties(sakuya PROPERTIES INSTALL_RPATH "$ORIGIN/lib" BUILD_WITH_INSTALL_RPATH ON)
  target_link_options(sakuya PRIVATE -Wl,--disable-new-dtags -Wl,-rpath-link,${VIPS_LIB_DIR})
endif()
sakuya_copy_runtime(sakuya)
sakuya_install(sakuya)

# --- Desktop app: a window around the server ----------------------------------------------------------
if(WIN32 OR (UNIX AND NOT APPLE))
  add_library(sakuya_window STATIC desktop/feed.cpp desktop/headless.cpp desktop/shared.cpp desktop/updates.cpp)
  target_include_directories(sakuya_window PUBLIC desktop)
  target_link_libraries(sakuya_window PUBLIC sakuya_base httplib)
  add_executable(sakuya_desktop desktop/main.cpp)
  target_link_libraries(sakuya_desktop PRIVATE sakuya_window)
  if(WIN32)
    include(cmake/webview2.cmake)
    set_target_properties(sakuya_desktop PROPERTIES OUTPUT_NAME Sakuya WIN32_EXECUTABLE ON)
    set_target_properties(sakuya PROPERTIES OUTPUT_NAME sakuya-server)
  else()
    target_sources(sakuya_window PRIVATE desktop/linux.cpp)
    set_target_properties(sakuya_desktop PROPERTIES OUTPUT_NAME sakuya-desktop)
  endif()
  set(SAKUYA_ICON "${CMAKE_CURRENT_SOURCE_DIR}/../apps/web/public/icon.png")
  add_custom_command(TARGET sakuya_desktop POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SAKUYA_ICON}" "$<TARGET_FILE_DIR:sakuya_desktop>" VERBATIM)
  install(TARGETS sakuya_desktop RUNTIME DESTINATION . COMPONENT desktop)
  install(FILES "${SAKUYA_ICON}" DESTINATION . COMPONENT desktop)
endif()

enable_testing()
file(GLOB TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
if(TEST_SOURCES)
  add_executable(sakuya_tests ${TEST_SOURCES})
  target_link_libraries(sakuya_tests PRIVATE sakuya_core)
  # The tests themselves needn't be fast, and there is a lot of them to compile.
  target_precompile_headers(sakuya_tests PRIVATE tests/helpers.hpp <httplib.h>)
  if(NOT MSVC)
    target_compile_options(sakuya_tests PRIVATE -O0)
  endif()
  if(TARGET sakuya_window)
    target_link_libraries(sakuya_tests PRIVATE sakuya_window)
  else()
    set_source_files_properties(tests/updates.cpp PROPERTIES HEADER_FILE_ONLY ON)
  endif()
  if(UNIX AND NOT APPLE)
    set_target_properties(sakuya_tests PROPERTIES INSTALL_RPATH "$ORIGIN/lib" BUILD_WITH_INSTALL_RPATH ON)
  elseif(APPLE)
    set_target_properties(sakuya_tests PROPERTIES INSTALL_RPATH "@executable_path/lib" BUILD_WITH_INSTALL_RPATH ON)
  endif()
  # While part of the server is still missing: a test of the rest links, and only calling what is missing fails.
  option(SAKUYA_PARTIAL_LINK "Link the tests even when functions are missing (Linux)" OFF)
  if(SAKUYA_PARTIAL_LINK)
    target_link_options(sakuya_tests PRIVATE -Wl,--unresolved-symbols=ignore-all)
  endif()
  sakuya_copy_runtime(sakuya_tests)
  add_test(NAME all COMMAND sakuya_tests)
endif()
