pkg_check_modules(LR_RUNNER REQUIRED IMPORTED_TARGET
  gtk+-3.0>=3.22 glib-2.0>=2.66 libsecret-1 gstreamer-video-1.0 avahi-client avahi-glib)

add_executable(${BINARY_NAME}
  Main.cpp
  Lan.cpp
  LanDiscovery.cpp
  Profile.cpp
  VideoWindow.cpp
  WorkspaceBridge.cpp
  WorkspaceValues.cpp
  "${FLUTTER_MANAGED_DIR}/generated_plugin_registrant.cc"
)
add_executable(lr_linux_workspace_test EXCLUDE_FROM_ALL
  "${CMAKE_CURRENT_SOURCE_DIR}/../../../../Test/LanRemote/Integration/LinuxWorkspace.cpp"
  WorkspaceValues.cpp)
target_include_directories(lr_linux_workspace_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(lr_linux_workspace_test PROPERTIES BUILD_WITH_INSTALL_RPATH OFF)
add_custom_target(lr_check_workspace
  COMMAND $<TARGET_FILE:lr_linux_workspace_test>
  DEPENDS lr_linux_workspace_test VERBATIM)
target_compile_definitions(${BINARY_NAME} PRIVATE APPLICATION_ID="${APPLICATION_ID}")
target_include_directories(${BINARY_NAME} PRIVATE "${FLUTTER_MANAGED_DIR}")
# Flutter exports part of LLVM's unwind API. Load the GNU unwinder first so
# libstdc++ uses a single implementation for both raising and unwinding exceptions.
foreach(Target IN ITEMS ${BINARY_NAME} lr_linux_workspace_test)
  apply_standard_settings(${Target})
  target_compile_features(${Target} PRIVATE cxx_std_20)
  set_target_properties(${Target} PROPERTIES CXX_EXTENSIONS OFF)
  target_link_libraries(${Target} PRIVATE
    "-Wl,--push-state,--no-as-needed" gcc_s "-Wl,--pop-state"
    flutter lr_portable_viewer PkgConfig::LR_RUNNER)
endforeach()
