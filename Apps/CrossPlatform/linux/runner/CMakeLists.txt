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
apply_standard_settings(${BINARY_NAME})
target_compile_features(${BINARY_NAME} PRIVATE cxx_std_20)
set_target_properties(${BINARY_NAME} PROPERTIES CXX_EXTENSIONS OFF)
target_compile_definitions(${BINARY_NAME} PRIVATE APPLICATION_ID="${APPLICATION_ID}")
target_include_directories(${BINARY_NAME} PRIVATE "${FLUTTER_MANAGED_DIR}")
# Flutter exports part of LLVM's unwind API. Load the GNU unwinder first so
# libstdc++ uses a single implementation for both raising and unwinding exceptions.
target_link_libraries(${BINARY_NAME} PRIVATE
  "-Wl,--push-state,--no-as-needed" gcc_s "-Wl,--pop-state"
  flutter lr_portable_viewer PkgConfig::LR_RUNNER)
