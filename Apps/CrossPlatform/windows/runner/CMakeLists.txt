cmake_minimum_required(VERSION 3.14)
project(runner LANGUAGES CXX)

# Define the application target. To change its name, change BINARY_NAME in the
# top-level CMakeLists.txt, not the value here, or `flutter run` will no longer
# work.
#
# Any new source files that you add to the application should be added here.
add_executable(${BINARY_NAME} WIN32
  "ReceiverView.cpp"
  "ReceiverClient.cpp"
  "FlutterWindow.cpp"
  "Main.cpp"
  "SessionQualityWindow.cpp"
  "Utils.cpp"
  "Win32Window.cpp"
  "WindowChrome.cpp"
  "Workspace/Bridge.cpp"
  "Workspace/Codec.cpp"
  "Workspace/Commands.cpp"
  "Workspace/FilePicker.cpp"
  "Workspace/MultiDisplay.cpp"
  "Workspace/SettingsOps.cpp"
  "Workspace/Snapshot.cpp"
  "Workspace/ViewerHost.cpp"
  "${FLUTTER_MANAGED_DIR}/generated_plugin_registrant.cc"
  "Runner.rc"
  "Runner.exe.manifest"
)

# Apply the standard set of build settings. This can be removed for applications
# that need different build settings.
target_compile_features(${BINARY_NAME} PRIVATE cxx_std_20)
target_compile_options(${BINARY_NAME} PRIVATE /utf-8 /W4 /EHsc /wd4100)

# Add preprocessor definitions for the build version.
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION=\"${FLUTTER_VERSION}\"")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_MAJOR=${FLUTTER_VERSION_MAJOR}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_MINOR=${FLUTTER_VERSION_MINOR}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_PATCH=${FLUTTER_VERSION_PATCH}")
target_compile_definitions(${BINARY_NAME} PRIVATE "FLUTTER_VERSION_BUILD=${FLUTTER_VERSION_BUILD}")

# Disable Windows macros that collide with C++ standard library functions.
target_compile_definitions(${BINARY_NAME} PRIVATE "NOMINMAX")

# Add dependency libraries and include directories. Add any application-specific
# dependencies here.
target_link_libraries(${BINARY_NAME} PRIVATE flutter flutter_wrapper_app lr_runtime lr_phone_control lr_installed_receiver wtsapi32)
target_link_libraries(${BINARY_NAME} PRIVATE dwmapi comctl32 winmm)
target_include_directories(${BINARY_NAME} PRIVATE
  "${CMAKE_SOURCE_DIR}"
  "${CMAKE_CURRENT_LIST_DIR}/../../../../Include/LanRemote/Platform/Windows/Detail"
)

# Run the Flutter tool portions of the build. This must not be removed.
add_dependencies(${BINARY_NAME} flutter_assemble LanRemoteReceiverService LanRemoteReceiverAgent)
