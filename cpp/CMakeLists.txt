cmake_minimum_required(VERSION 3.25)

# The root package.json is the one source of truth for the version, as it is for the web app.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../package.json" SAKUYA_PACKAGE_JSON)
string(JSON SAKUYA_VERSION GET "${SAKUYA_PACKAGE_JSON}" version)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../package.json")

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
add_executable(embed_web tools/embed_web.cpp)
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
  COMMAND ${CMAKE_COMMAND} -DWEB_DIST=${WEB_ARG} -DOUT=${WEB_CPP} -DEMBED=$<TARGET_FILE:embed_web>
          -DWORK=${CMAKE_CURRENT_BINARY_DIR}/web -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web.cmake"
  DEPENDS embed_web ${WEB_FILES} cmake/embed_web.cmake
  VERBATIM)

# --- Server ---------------------------------------------------------------------------------------
file(GLOB_RECURSE SAKUYA_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(REMOVE_ITEM SAKUYA_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")

# A library, so the tests link the same code the executable runs.
add_library(sakuya_core STATIC ${SAKUYA_SOURCES} "${WEB_CPP}")
target_include_directories(sakuya_core PUBLIC src)
target_compile_definitions(sakuya_core PUBLIC SAKUYA_VERSION="${SAKUYA_VERSION}")
target_precompile_headers(sakuya_core PRIVATE src/pch.hpp)
target_link_libraries(sakuya_core PUBLIC sqlite httplib json vips onnxruntime Threads::Threads ${CMAKE_DL_LIBS})

if(MSVC)
  target_compile_options(sakuya_core PUBLIC /utf-8 /permissive- /EHsc /bigobj)
  target_compile_definitions(sakuya_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(sakuya_core PUBLIC ws2_32 shell32 ole32)
else()
  target_compile_options(sakuya_core PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC 15 raises it on the destructor of any std::variant that holds a vector.
    target_compile_options(sakuya_core PRIVATE -Wno-free-nonheap-object)
  endif()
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

enable_testing()
file(GLOB TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
if(TEST_SOURCES)
  add_executable(sakuya_tests ${TEST_SOURCES})
  target_link_libraries(sakuya_tests PRIVATE sakuya_core)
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
