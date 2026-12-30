# Every third-party library, pinned by version and checksum. Nothing needs installing first: the two
# big ones (libvips and onnxruntime) come as the same prebuilt files the Bun version used, the rest is
# source. Downloads go to the build folder, or once to FETCHCONTENT_BASE_DIR when that is set.
include(FetchContent)
find_package(Threads REQUIRED)
set(FETCHCONTENT_QUIET ON)

function(sakuya_fetch name url hash)
  FetchContent_Declare(${name} URL "${url}" URL_HASH "${hash}" DOWNLOAD_NO_PROGRESS ON SOURCE_SUBDIR none)
  FetchContent_MakeAvailable(${name})
  set(${name}_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# --- SQLite ---------------------------------------------------------------------------------------
sakuya_fetch(dep_sqlite https://sqlite.org/2026/sqlite-amalgamation-3530200.zip
  SHA256=8a310d0a16c7a90cacd4c884e70faa51c902afed2a89f63aaa0126ab83558a32)
add_library(sqlite STATIC "${dep_sqlite_DIR}/sqlite3.c")
target_include_directories(sqlite SYSTEM PUBLIC "${dep_sqlite_DIR}")
# THREADSAFE=2: a connection is only ever used by the thread holding the app lock, so SQLite needs no
# lock of its own around every call.
target_compile_definitions(sqlite PRIVATE
  SQLITE_ENABLE_FTS5 SQLITE_ENABLE_MATH_FUNCTIONS SQLITE_THREADSAFE=2 SQLITE_DQS=0 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_LIKE_DOESNT_MATCH_BLOBS
  SQLITE_OMIT_DEPRECATED SQLITE_OMIT_SHARED_CACHE SQLITE_USE_ALLOCA SQLITE_TEMP_STORE=2)
if(UNIX)
  target_link_libraries(sqlite PUBLIC m ${CMAKE_DL_LIBS})
endif()

# --- HTTP and JSON (headers only) -------------------------------------------------------------------
sakuya_fetch(dep_httplib https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.71.0.tar.gz
  SHA256=b66e15b68cd154e44192fcf76299d5b13c88a820361b14b48da75702f43a6bd0)
add_library(httplib INTERFACE)
target_include_directories(httplib SYSTEM INTERFACE "${dep_httplib_DIR}")

sakuya_fetch(dep_json https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
  SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa)
add_library(json INTERFACE)
target_include_directories(json SYSTEM INTERFACE "${dep_json_DIR}/include")

# --- Which platform ---------------------------------------------------------------------------------
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" ARCH)
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  string(TOLOWER "${CMAKE_OSX_ARCHITECTURES}" ARCH)
endif()
if(ARCH MATCHES "arm64|aarch64")
  set(ARCH arm64)
else()
  set(ARCH x64)
endif()

# --- libvips ----------------------------------------------------------------------------------------
if(WIN32)
  if(NOT ARCH STREQUAL "x64")
    message(FATAL_ERROR "On Windows only x64 is set up here.")
  endif()
  sakuya_fetch(dep_vips https://github.com/libvips/build-win64-mxe/releases/download/v8.18.7/vips-dev-x64-web-8.18.7.zip
    SHA256=3a122eb3d588690008216f786338e2f9329dba3c3c2768b5933cf7299d549241)
  set(VIPS_INCLUDE "${dep_vips_DIR}/include")
  set(VIPS_LIB_DIR "${dep_vips_DIR}/lib")
  file(GLOB VIPS_RUNTIME "${dep_vips_DIR}/bin/*.dll")
  set(VIPS_LINK "${VIPS_LIB_DIR}/libvips.lib" "${VIPS_LIB_DIR}/libgobject-2.0.lib" "${VIPS_LIB_DIR}/libglib-2.0.lib")
else()
  if(APPLE)
    set(VIPS_PLATFORM darwin-${ARCH})
  else()
    set(VIPS_PLATFORM linux-${ARCH})
  endif()
  set(VIPS_HASH_linux-x64 189fff4925db9f04837acd36ba60779c324b15c433c3c6b5f15f1fca1aabead579d79b4e10c7489a38f18f502869f311cf9e85dcf1e07ed9e3d5010a494d7393)
  set(VIPS_HASH_linux-arm64 6377605ffea513642141bf86c72d166717e0f4c126fc90636a66694b622494fef1210a0a378873026eca70c546b5a543b779de13d38a042eef01fa2703f2ebd4)
  set(VIPS_HASH_darwin-arm64 e51f3d9c162245d5254962713e13be195b5a5f35d2c4a9d1bbfc6a327dca4c0dcbf4407d3b2fcff8d9f67f6be584fb94772fd9bac6f60daadbc93a4609f103bb)
  set(VIPS_HASH_darwin-x64 891d8e287f34ca2d14f9d529972877ff176916fa6ce98902c2c5de9c8271ab1475bfda3ec6d29319b4bd1fb729b3ed95c6373c0758fdea9ef93664c68c886da5)
  sakuya_fetch(dep_vipsdev https://registry.npmjs.org/@img/sharp-libvips-dev/-/sharp-libvips-dev-1.3.4.tgz
    SHA256=e9dd5562c219d44cab7ce811906773a1354b583ed4bfa5115e1cdc954a0290aa)
  sakuya_fetch(dep_vips https://registry.npmjs.org/@img/sharp-libvips-${VIPS_PLATFORM}/-/sharp-libvips-${VIPS_PLATFORM}-1.3.4.tgz
    SHA512=${VIPS_HASH_${VIPS_PLATFORM}})
  set(VIPS_INCLUDE "${dep_vipsdev_DIR}/include")
  set(VIPS_LIB_DIR "${dep_vips_DIR}/lib")
  file(GLOB VIPS_RUNTIME "${VIPS_LIB_DIR}/libvips-cpp*")
  set(VIPS_LINK ${VIPS_RUNTIME})
  # glibconfig.h differs per platform, so it comes with the library and not with the headers.
  set(VIPS_GLIB_CONFIG "${VIPS_LIB_DIR}/glib-2.0/include")
endif()
add_library(vips INTERFACE)
target_include_directories(vips SYSTEM INTERFACE "${VIPS_INCLUDE}" "${VIPS_INCLUDE}/glib-2.0" ${VIPS_GLIB_CONFIG} "${VIPS_LIB_DIR}/glib-2.0/include")
target_link_libraries(vips INTERFACE ${VIPS_LINK})

# --- onnxruntime --------------------------------------------------------------------------------------
set(ORT_BASE https://github.com/microsoft/onnxruntime/releases/download/v1.31.1/onnxruntime)
if(WIN32)
  sakuya_fetch(dep_ort ${ORT_BASE}-win-x64-1.31.1.zip SHA256=5869e26bb25314375f2d5ef1877e3ea06b1543d6c710e6e4a1ec2f7177ab4b2c)
  set(ORT_RUNTIME "${dep_ort_DIR}/lib/onnxruntime.dll")
  set(ORT_LINK "${dep_ort_DIR}/lib/onnxruntime.lib")
elseif(APPLE)
  if(NOT ARCH STREQUAL "arm64")
    message(FATAL_ERROR "onnxruntime publishes no build for Intel Macs any more.")
  endif()
  sakuya_fetch(dep_ort ${ORT_BASE}-osx-arm64-1.31.1.tgz SHA256=2e1344a1926ee50eb25b38153cb6992c3567515aef0e677a1a520a1798896d6f)
  # The name the library gives itself, which is the one a program looks for.
  set(ORT_RUNTIME "${dep_ort_DIR}/lib/libonnxruntime.1.dylib")
  set(ORT_LINK "${ORT_RUNTIME}")
elseif(ARCH STREQUAL "arm64")
  sakuya_fetch(dep_ort ${ORT_BASE}-linux-aarch64-1.31.1.tgz SHA256=5317505e2da99be65f8e2775ba3c2afd6d2961fd78aba1bd8f56159f48820c78)
  set(ORT_RUNTIME "${dep_ort_DIR}/lib/libonnxruntime.so.1")
  set(ORT_LINK "${ORT_RUNTIME}")
else()
  sakuya_fetch(dep_ort ${ORT_BASE}-linux-x64-1.31.1.tgz SHA256=c849e36a1ef3e22d4ff217b9d1ce4a3cf5b9467b975610913ae959ad5b16bdc9)
  set(ORT_RUNTIME "${dep_ort_DIR}/lib/libonnxruntime.so.1")
  set(ORT_LINK "${ORT_RUNTIME}")
endif()
add_library(onnxruntime INTERFACE)
target_include_directories(onnxruntime SYSTEM INTERFACE "${dep_ort_DIR}/include")
target_link_libraries(onnxruntime INTERFACE "${ORT_LINK}")

# Put the shared libraries where the executable looks for them.
function(sakuya_copy_runtime target)
  if(WIN32)
    set(DEST "$<TARGET_FILE_DIR:${target}>")
  else()
    set(DEST "$<TARGET_FILE_DIR:${target}>/lib")
  endif()
  # copy follows links, so a versioned name ends up as the real file.
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${DEST}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${VIPS_RUNTIME} ${ORT_RUNTIME} "${DEST}"
    VERBATIM)
endfunction()

function(sakuya_install target)
  install(TARGETS ${target} RUNTIME DESTINATION .)
  if(WIN32)
    install(FILES ${VIPS_RUNTIME} ${ORT_RUNTIME} DESTINATION .)
  else()
    foreach(LIB ${VIPS_RUNTIME} ${ORT_RUNTIME})
      get_filename_component(NAME "${LIB}" NAME)
      get_filename_component(REAL "${LIB}" REALPATH)
      install(PROGRAMS "${REAL}" DESTINATION lib RENAME "${NAME}")
    endforeach()
  endif()
endfunction()
