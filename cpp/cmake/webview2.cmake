# The desktop app's window on Windows: the header and the small loader of the browser engine Windows has.
sakuya_fetch(dep_webview2 https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4443.33/microsoft.web.webview2.1.0.4443.33.nupkg
  SHA256=a570cb0767db31c525040c4f889aa32cedbd71ff92d5fc2e0e98b85f9530d44b)
# MinGW has this header in lowercase, and Linux tells the two apart.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/webview2/EventToken.h" "#include <eventtoken.h>\n")
set(WEBVIEW2_LOADER "${dep_webview2_DIR}/build/native/x64/WebView2Loader.dll")

target_sources(sakuya_window PRIVATE desktop/windows.cpp)
target_include_directories(sakuya_window SYSTEM PRIVATE "${dep_webview2_DIR}/build/native/include")
if(MINGW)
  target_include_directories(sakuya_window SYSTEM PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/webview2")
endif()
target_link_libraries(sakuya_window PUBLIC dwmapi advapi32 ole32 shell32 user32 gdi32)

enable_language(RC)
string(REPLACE "." "," SAKUYA_VERSION_NUMBERS "${SAKUYA_VERSION}")
configure_file(desktop/sakuya.rc.in "${CMAKE_CURRENT_BINARY_DIR}/sakuya.rc" @ONLY)
target_sources(sakuya_desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sakuya.rc")
target_include_directories(sakuya_desktop PRIVATE desktop)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/sakuya.rc" PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/desktop/icon.ico;${CMAKE_CURRENT_SOURCE_DIR}/desktop/sakuya.manifest")
add_custom_command(TARGET sakuya_desktop POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WEBVIEW2_LOADER}" "$<TARGET_FILE_DIR:sakuya_desktop>" VERBATIM)
install(FILES "${WEBVIEW2_LOADER}" DESTINATION . COMPONENT desktop)
