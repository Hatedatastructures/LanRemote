cmake_minimum_required(VERSION 3.25)
project(LanRemote VERSION 0.6.52 LANGUAGES CXX)

include(CTest)
option(LR_WINDOWS "Build the Windows transport and application support" ${WIN32})
option(LR_SIGNALING "Build the portable TLS signaling library" ${LR_WINDOWS})
option(LR_MEDIA "Build the GStreamer endpoint" ${LR_WINDOWS})
option(LR_LINUX_VIEWER "Build the Linux remote desktop viewer" OFF)
option(LR_LINUX_TERMINAL_HOST "Build the interactive Linux terminal receiver" ${LR_LINUX_VIEWER})
set(LR_GST_ROOT "" CACHE PATH "GStreamer MSVC x64 development root")
set(LR_BOOST_INCLUDE "" CACHE PATH "Directory containing boost/asio.hpp")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    add_compile_options(/utf-8 /permissive- /W4 /EHsc)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(lr_core STATIC
    Src/LanRemote/Core/Protocol.cpp
    Src/LanRemote/Core/Pairing.cpp
    Src/LanRemote/Core/WireVideo.cpp
    Src/LanRemote/Core/Input.cpp
    Src/LanRemote/Core/Quality.cpp
    Src/LanRemote/Core/Authorization.cpp
    Src/LanRemote/Core/Fec.cpp
    Src/LanRemote/Core/DirectTransport.cpp
    Src/LanRemote/Core/NetworkProfile.cpp
    Src/LanRemote/Core/Team.cpp)
target_include_directories(lr_core PUBLIC Include)

if(LR_WINDOWS AND (NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8))
    message(FATAL_ERROR "Windows support requires a Windows x64 toolchain")
endif()

if(LR_WINDOWS OR LR_SIGNALING OR LR_LINUX_VIEWER)
    if(NOT LR_BOOST_INCLUDE)
        find_path(LR_BOOST_HEADERS boost/asio.hpp REQUIRED)
        set(LR_BOOST_INCLUDE "${LR_BOOST_HEADERS}")
    endif()
    find_package(OpenSSL 3 REQUIRED COMPONENTS SSL Crypto)
    find_package(Threads REQUIRED)
    add_library(lr_signaling STATIC Src/LanRemote/Signaling/Identity.cpp Src/LanRemote/Signaling/Tls.cpp
        Src/LanRemote/Signaling/Control.cpp Src/LanRemote/Signaling/Hub.cpp Src/LanRemote/Signaling/HubWorkspace.cpp
        Src/LanRemote/Signaling/TurnTls.cpp Src/LanRemote/Signaling/Proxy.cpp Src/LanRemote/Signaling/P2pPunch.cpp)
    target_include_directories(lr_signaling SYSTEM PUBLIC "${LR_BOOST_INCLUDE}")
    target_compile_definitions(lr_signaling PUBLIC BOOST_ALL_NO_LIB BOOST_ASIO_NO_DEPRECATED)
    target_link_libraries(lr_signaling PUBLIC lr_core OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
    if(WIN32)
        target_compile_definitions(lr_signaling PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
        target_link_libraries(lr_signaling PUBLIC ws2_32 mswsock)
    endif()
    if((LR_WINDOWS AND LR_MEDIA) OR (LR_LINUX_TERMINAL_HOST AND CMAKE_SYSTEM_NAME STREQUAL "Linux"))
        add_library(lr_terminal STATIC Src/LanRemote/Terminal/TerminalHost.cpp)
        target_link_libraries(lr_terminal PUBLIC lr_signaling)
        if(WIN32)
            target_sources(lr_terminal PRIVATE Src/LanRemote/Platform/Windows/Terminal.cpp)
            target_link_libraries(lr_terminal PRIVATE shell32 ole32 advapi32 version)
        else()
            target_sources(lr_terminal PRIVATE Src/LanRemote/Platform/Linux/Terminal.cpp)
            target_link_libraries(lr_terminal PRIVATE util)
            set(LR_LINUX_RUNNER "${CMAKE_CURRENT_SOURCE_DIR}/Apps/CrossPlatform/linux/runner")
            add_executable(lanremote-terminal-host Src/LanRemote/Platform/Linux/TerminalMain.cpp "${LR_LINUX_RUNNER}/Lan.cpp")
            target_include_directories(lanremote-terminal-host PRIVATE "${LR_LINUX_RUNNER}")
            target_link_libraries(lanremote-terminal-host PRIVATE lr_terminal)
            find_package(PkgConfig QUIET)
            if(PkgConfig_FOUND)
                pkg_check_modules(LR_HOST_KEYRING QUIET IMPORTED_TARGET libsecret-1)
            endif()
            if(LR_HOST_KEYRING_FOUND)
                target_sources(lanremote-terminal-host PRIVATE "${LR_LINUX_RUNNER}/Profile.cpp")
                target_compile_definitions(lanremote-terminal-host PRIVATE LR_TERMINAL_KEYRING)
                target_link_libraries(lanremote-terminal-host PRIVATE PkgConfig::LR_HOST_KEYRING)
            endif()
        endif()
    endif()
endif()

if(LR_WINDOWS)
    add_library(lr_installed_receiver STATIC Src/LanRemote/Platform/Windows/InstalledReceiver.cpp
        Src/LanRemote/Platform/Windows/ReceiverPipe.cpp)
    target_include_directories(lr_installed_receiver PUBLIC Include)
    target_compile_definitions(lr_installed_receiver PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
    target_link_libraries(lr_installed_receiver PUBLIC advapi32 shell32 ole32 uuid user32)
    add_executable(LanRemoteReceiverService Src/LanRemote/Platform/Windows/ReceiverService.cpp)
    target_compile_definitions(LanRemoteReceiverService PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
    target_link_libraries(LanRemoteReceiverService PRIVATE lr_installed_receiver iphlpapi wtsapi32)
    add_library(lr_windows STATIC
        Src/LanRemote/Platform/Windows/System.cpp
        Src/LanRemote/Platform/Windows/Discovery.cpp
        Src/LanRemote/Platform/Windows/Credentials.cpp
        Src/LanRemote/Platform/Windows/Network.cpp
        Src/LanRemote/Platform/Windows/Display/Topology.cpp
        Src/LanRemote/Platform/Windows/Display/ScreenLease.cpp
        Src/LanRemote/Platform/Windows/Display/VirtualDisplay.cpp
        Src/LanRemote/Platform/Windows/DevicePreferences.cpp
        Src/LanRemote/Platform/Windows/Clipboard.cpp)
    target_include_directories(lr_windows PRIVATE Include/LanRemote/Platform/Windows/Detail)
    target_compile_definitions(lr_windows PRIVATE UNICODE _UNICODE)
    target_link_libraries(lr_windows PUBLIC lr_signaling crypt32 iphlpapi dnsapi ole32 oleaut32 uuid user32 cfgmgr32 shell32 advapi32 windowscodecs)
    add_library(lr_desktop STATIC
        Src/LanRemote/Platform/Windows/Desktop/InputInjector.cpp
        Src/LanRemote/Platform/Windows/Desktop/InputWorker.cpp
        Src/LanRemote/Platform/Windows/Desktop/InputEvents.cpp
        Src/LanRemote/Platform/Windows/Desktop/VirtualWindowRouter.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionChrome.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionLayout.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionMenus.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionPaint.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionButtons.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionInput.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionCommands.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionProcs.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionThread.cpp
        Src/LanRemote/Platform/Windows/Desktop/SessionWindow.cpp)
    target_include_directories(lr_desktop PRIVATE Include/LanRemote/Platform/Windows/Detail)
    target_compile_definitions(lr_desktop PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
    target_link_libraries(lr_desktop PUBLIC lr_core lr_windows advapi32 user32 gdi32 comctl32 dwmapi imm32)
    if(LR_MEDIA)
        if(NOT LR_GST_ROOT)
            message(FATAL_ERROR "Set LR_GST_ROOT to the GStreamer MSVC x64 SDK")
        endif()
        add_library(lr_media STATIC
            Src/LanRemote/Media/WinThreadPolicy.cpp
            Src/LanRemote/Media/EncoderControl.cpp
            Src/LanRemote/Media/IceSdp.cpp
            Src/LanRemote/Media/MediaCaps.cpp
            Src/LanRemote/Media/DirectVideoBridge.cpp
            Src/LanRemote/Media/SessionRecorder.cpp
            Src/LanRemote/Media/DataChannelInput.cpp
            Src/LanRemote/Media/Endpoint.cpp
            Src/LanRemote/Media/HdrCapture.cpp
            Src/LanRemote/Media/HdrTonemap.cpp
            Src/LanRemote/Media/DxgiDuplicator.cpp
            Src/LanRemote/Media/NativeDxgiPresenter.cpp
            Src/LanRemote/Media/DirectLan.cpp
            Src/LanRemote/Media/DirectLanReceive.cpp
            Src/LanRemote/Media/DirectLanCursor.cpp
            Src/LanRemote/Media/MobileDirectHost.cpp
            Src/LanRemote/Media/WasapiLoopback.cpp
            Src/LanRemote/Media/MobileUdpFec.cpp
            Src/LanRemote/Media/MobileTcpLink.cpp
            Src/LanRemote/Media/FastInputChannel.cpp
            Src/LanRemote/Media/FastInputSender.cpp)
        target_include_directories(lr_media PRIVATE Include/LanRemote/Media/Detail)
        set(LR_GST_INCLUDES
            "${LR_GST_ROOT}/include/gstreamer-1.0" "${LR_GST_ROOT}/include/glib-2.0"
            "${LR_GST_ROOT}/lib/glib-2.0/include" "${LR_GST_ROOT}/lib/gstreamer-1.0/include")
        target_include_directories(lr_media SYSTEM PRIVATE "${LR_BOOST_INCLUDE}" ${LR_GST_INCLUDES})
        target_compile_definitions(lr_media PRIVATE GST_USE_UNSTABLE_API BOOST_ALL_NO_LIB BOOST_ASIO_NO_DEPRECATED _WIN32_WINNT=0x0A00)
        foreach(lib IN ITEMS gstreamer-1.0 gstbase-1.0 gstsdp-1.0 gstwebrtc-1.0
                gstvideo-1.0 gstrtp-1.0 gstd3d11-1.0 gstapp-1.0 gobject-2.0 glib-2.0)
            find_library(LR_GST_${lib} NAMES ${lib} PATHS "${LR_GST_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
            target_link_libraries(lr_media PRIVATE "${LR_GST_${lib}}")
        endforeach()
        add_library(lr_dxgi STATIC Src/LanRemote/Media/DxgiSurface.cpp)
        target_include_directories(lr_dxgi SYSTEM PRIVATE ${LR_GST_INCLUDES})
        target_compile_definitions(lr_dxgi PRIVATE GST_USE_UNSTABLE_API NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
        target_link_libraries(lr_dxgi PUBLIC lr_core d3d11 dxgi user32
            "${LR_GST_gstreamer-1.0}" "${LR_GST_gstvideo-1.0}" "${LR_GST_gstd3d11-1.0}" "${LR_GST_gobject-2.0}")
        target_link_libraries(lr_media PUBLIC lr_signaling lr_dxgi OpenSSL::Crypto ws2_32 d3dcompiler runtimeobject ole32 uuid winmm)
        target_compile_definitions(lr_media PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        # 独立解耦的 Windows -> Android 局域网真息屏远控模块（与 lr_runtime 主控核心零耦合）
        add_library(lr_phone_control STATIC
            Src/LanRemote/PhoneControl/PhoneCrypto.cpp
            Src/LanRemote/PhoneControl/PhoneUdp.cpp
            Src/LanRemote/PhoneControl/AdbBootstrap.cpp
            Src/LanRemote/PhoneControl/PhoneDecoder.cpp
            Src/LanRemote/PhoneControl/PhoneAudioPlayer.cpp
            Src/LanRemote/PhoneControl/PhoneAppDrawer.cpp
            Src/LanRemote/PhoneControl/PhoneChrome.cpp
            Src/LanRemote/PhoneControl/PhoneWindow.cpp
            Src/LanRemote/PhoneControl/PhoneClient.cpp)
        target_include_directories(lr_phone_control PUBLIC Include)
        target_include_directories(lr_phone_control PRIVATE Include/LanRemote/PhoneControl/Detail)
        target_include_directories(lr_phone_control SYSTEM PRIVATE ${LR_GST_INCLUDES})
        target_compile_definitions(lr_phone_control PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 UNICODE _UNICODE)
        target_link_libraries(lr_phone_control PUBLIC lr_dxgi OpenSSL::Crypto ws2_32 dwmapi uxtheme gdi32 d2d1 dwrite ole32 uuid winmm
            "${LR_GST_gstapp-1.0}" "${LR_GST_glib-2.0}")
        add_library(lr_runtime STATIC
            Src/LanRemote/Platform/Windows/Runtime/Account.cpp
            Src/LanRemote/Platform/Windows/Runtime/ClipboardSync.cpp
            Src/LanRemote/Platform/Windows/Runtime/Helpers.cpp
            Src/LanRemote/Platform/Windows/Runtime/HostControl.cpp
            Src/LanRemote/Platform/Windows/Runtime/HostDisplay.cpp
            Src/LanRemote/Platform/Windows/Runtime/HostMedia.cpp
            Src/LanRemote/Platform/Windows/Runtime/HostMobileDirect.cpp
            Src/LanRemote/Platform/Windows/Runtime/HostSession.cpp
            Src/LanRemote/Platform/Windows/Runtime/HostSpecs.cpp
            Src/LanRemote/Platform/Windows/Runtime/HubSignaling.cpp
            Src/LanRemote/Platform/Windows/Runtime/Inbound.cpp
            Src/LanRemote/Platform/Windows/Runtime/InboundTools.cpp
            Src/LanRemote/Platform/Windows/Runtime/InputPermit.cpp
            Src/LanRemote/Platform/Windows/Runtime/MediaPolicy.cpp
            Src/LanRemote/Platform/Windows/Runtime/Pairing.cpp
            Src/LanRemote/Platform/Windows/Runtime/DeviceList.cpp
            Src/LanRemote/Platform/Windows/Runtime/Service.cpp
            Src/LanRemote/Platform/Windows/Runtime/ServiceControl.cpp
            Src/LanRemote/Platform/Windows/Runtime/ServiceSession.cpp
            Src/LanRemote/Platform/Windows/Runtime/ViewerControl.cpp
            Src/LanRemote/Platform/Windows/Runtime/ViewerHandshake.cpp
            Src/LanRemote/Platform/Windows/Runtime/ViewerQuality.cpp
            Src/LanRemote/Platform/Windows/Runtime/ViewerSession.cpp
            Src/LanRemote/Platform/Windows/Runtime/ViewerStreams.cpp
            Src/LanRemote/Platform/Windows/Runtime/WorkspaceHub.cpp
            Src/LanRemote/Platform/Windows/FileTransfer.cpp
            Src/LanRemote/Platform/Windows/RichClipboard.cpp
            Src/LanRemote/Platform/Windows/WorkspaceText.cpp
            Src/LanRemote/Platform/Windows/PortMapping.cpp
            Src/LanRemote/Platform/Windows/WakeOnLan.cpp
            Src/LanRemote/Platform/Windows/PrivacyScreen.cpp
            Src/LanRemote/Platform/Windows/GamepadHost.cpp
            Src/LanRemote/Platform/Windows/PreviewSnapshot.cpp
            Src/LanRemote/Platform/Windows/DevPreviewHost.cpp
            Src/LanRemote/Platform/Windows/GameLibrary.cpp
            Src/LanRemote/Platform/Windows/VoiceChannel.cpp)
        target_include_directories(lr_runtime PRIVATE
            Include/LanRemote/Platform/Windows/Detail)
        target_link_libraries(lr_runtime PUBLIC lr_desktop lr_windows lr_media lr_terminal bcrypt)
        add_executable(LanRemoteReceiverAgent Src/LanRemote/Platform/Windows/ReceiverAgent.cpp
            Src/LanRemote/Platform/Windows/ReceiverProfile.cpp)
        target_link_libraries(LanRemoteReceiverAgent PRIVATE lr_runtime lr_installed_receiver wtsapi32)
    endif()
endif()

if(LR_LINUX_VIEWER)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "The Linux viewer requires a Linux toolchain")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LR_GST REQUIRED IMPORTED_TARGET
        gstreamer-1.0 gstreamer-base-1.0 gstreamer-app-1.0 gstreamer-video-1.0
        gstreamer-webrtc-1.0 gstreamer-sdp-1.0 gstreamer-rtp-1.0)
    add_library(lr_media STATIC
        Src/LanRemote/Media/EncoderControl.cpp
        Src/LanRemote/Media/IceSdp.cpp
        Src/LanRemote/Media/MediaCaps.cpp
        Src/LanRemote/Media/DirectVideoBridge.cpp
        Src/LanRemote/Media/SessionRecorder.cpp
        Src/LanRemote/Media/DataChannelInput.cpp
        Src/LanRemote/Media/Endpoint.cpp)
    target_include_directories(lr_media PRIVATE Include/LanRemote/Media/Detail)
    target_compile_definitions(lr_media PRIVATE GST_USE_UNSTABLE_API)
    target_link_libraries(lr_media PUBLIC lr_core PkgConfig::LR_GST)
    add_library(lr_portable_viewer STATIC Src/LanRemote/Controller/Viewer.cpp)
    target_link_libraries(lr_portable_viewer PUBLIC lr_signaling lr_media)
endif()

if(BUILD_TESTING)
    add_executable(lr_core_tests Test/LanRemote/Unit/Core.cpp)
    target_link_libraries(lr_core_tests PRIVATE lr_core)
    add_test(NAME core COMMAND lr_core_tests)
    add_executable(lr_property_tests Test/LanRemote/Unit/PropertyTests.cpp)
    target_link_libraries(lr_property_tests PRIVATE lr_core)
    add_test(NAME property_tests COMMAND lr_property_tests)
    add_executable(lr_regression_tests Test/LanRemote/Unit/Regression.cpp)
    target_link_libraries(lr_regression_tests PRIVATE lr_core)
    add_test(NAME regression_properties COMMAND lr_regression_tests)
    set_tests_properties(regression_properties PROPERTIES TIMEOUT 60)
    if(TARGET lr_signaling)
        add_executable(lr_tls_tests Test/LanRemote/Integration/Tls.cpp)
        target_link_libraries(lr_tls_tests PRIVATE lr_signaling)
        if(TARGET lr_windows)
            target_compile_definitions(lr_tls_tests PRIVATE LR_TEST_WINDOWS_CREDENTIALS)
            target_link_libraries(lr_tls_tests PRIVATE lr_windows)
        endif()
        add_test(NAME tls COMMAND lr_tls_tests)
        set_tests_properties(tls PROPERTIES TIMEOUT 30)
    endif()
    if(TARGET lr_portable_viewer)
        add_executable(lr_portable_lan_probe Test/LanRemote/Integration/PortableLan.cpp)
        target_link_libraries(lr_portable_lan_probe PRIVATE lr_portable_viewer)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME linux_viewer_loopback COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Test/LanRemote/Integration/LinuxViewer.py" $<TARGET_FILE:lr_portable_lan_probe>)
            add_test(NAME linux_viewer_state_only COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Test/LanRemote/Integration/LinuxViewer.py" $<TARGET_FILE:lr_portable_lan_probe> --state-only)
            set_tests_properties(linux_viewer_loopback linux_viewer_state_only PROPERTIES TIMEOUT 80)
        endif()
        pkg_check_modules(LR_AVAHI REQUIRED IMPORTED_TARGET avahi-client avahi-glib)
        add_executable(lr_linux_discovery_probe Test/LanRemote/Integration/LinuxDiscovery.cpp
            Apps/CrossPlatform/linux/runner/Lan.cpp Apps/CrossPlatform/linux/runner/LanDiscovery.cpp)
        target_include_directories(lr_linux_discovery_probe PRIVATE Apps/CrossPlatform/linux/runner)
        target_link_libraries(lr_linux_discovery_probe PRIVATE lr_core PkgConfig::LR_AVAHI)
    endif()
    if(LR_WINDOWS AND TARGET lr_media)
        add_executable(lr_dxgi_tests Test/LanRemote/Integration/DxgiSurface.cpp)
        target_include_directories(lr_dxgi_tests SYSTEM PRIVATE ${LR_GST_INCLUDES})
        target_compile_definitions(lr_dxgi_tests PRIVATE GST_USE_UNSTABLE_API NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
        target_link_libraries(lr_dxgi_tests PRIVATE lr_media)
        add_test(NAME dxgi_surface COMMAND lr_dxgi_tests)
        set_tests_properties(dxgi_surface PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
        add_executable(lr_receiver_view_tests Test/LanRemote/Integration/ReceiverView.cpp
            Apps/CrossPlatform/windows/runner/ReceiverView.cpp)
        target_include_directories(lr_receiver_view_tests PRIVATE Apps/CrossPlatform/windows/runner)
        target_link_libraries(lr_receiver_view_tests PRIVATE lr_installed_receiver)
        add_test(NAME receiver_view_switch COMMAND lr_receiver_view_tests)
        add_executable(lr_win_input_tests Test/LanRemote/Integration/WindowsInput.cpp)
        target_link_libraries(lr_win_input_tests PRIVATE lr_desktop)
        add_test(NAME windows_input_replay COMMAND lr_win_input_tests)
        add_executable(lr_portable_lan_probe Test/LanRemote/Integration/PortableLan.cpp)
        target_link_libraries(lr_portable_lan_probe PRIVATE lr_runtime)
        add_executable(lr_peer Test/LanRemote/Integration/Peer.cpp)
        target_link_libraries(lr_peer PRIVATE lr_desktop lr_runtime)
        add_executable(lr_runtime_tests Test/LanRemote/Integration/Runtime.cpp)
        add_executable(lr_mobile_file_fixture Test/LanRemote/Integration/MobileFiles.cpp
            Test/LanRemote/Integration/LocalDesktop.cpp)
        target_link_libraries(lr_mobile_file_fixture PRIVATE lr_runtime)
        target_link_libraries(lr_runtime_tests PRIVATE lr_runtime)
        add_executable(lr_workspace_hub_probe Test/LanRemote/Integration/WorkspaceHub.cpp)
        target_include_directories(lr_workspace_hub_probe PRIVATE Include/LanRemote/Platform/Windows/Detail)
        target_link_libraries(lr_workspace_hub_probe PRIVATE lr_runtime)
        add_test(NAME runtime_pairing COMMAND lr_runtime_tests)
        set_tests_properties(runtime_pairing PROPERTIES TIMEOUT 30)
        add_library(lr_remote_fixture OBJECT Test/LanRemote/Integration/Remote.cpp Test/LanRemote/Integration/SessionPerformance.cpp)
        target_link_libraries(lr_remote_fixture PUBLIC lr_runtime shell32 psapi)
        add_executable(lr_remote_tests)
        target_link_libraries(lr_remote_tests PRIVATE lr_remote_fixture)
        add_executable(lr_isolated_tests Test/LanRemote/Integration/LocalDesktop.cpp)
        target_link_libraries(lr_isolated_tests PRIVATE lr_remote_fixture)
        add_test(NAME remote_loopback COMMAND lr_remote_tests)
        add_test(NAME display_extension_loopback COMMAND lr_isolated_tests --feature workspace-extensions)
        add_test(NAME video_rollback_loopback COMMAND lr_remote_tests --feature video-rollback)
        add_test(NAME sas_policy_loopback COMMAND lr_remote_tests --sas-policy)
        set_tests_properties(sas_policy_loopback PROPERTIES TIMEOUT 45)
        add_test(NAME offline_account_clipboard COMMAND lr_isolated_tests --offline-account-clipboard)
        set_tests_properties(display_extension_loopback offline_account_clipboard PROPERTIES LABELS isolated)
        add_test(NAME text_shortcuts COMMAND lr_remote_tests --text-shortcuts)
        set_tests_properties(offline_account_clipboard text_shortcuts PROPERTIES TIMEOUT 45)
        set_tests_properties(remote_loopback PROPERTIES TIMEOUT 75)
        set_tests_properties(display_extension_loopback PROPERTIES TIMEOUT 100)
        set_tests_properties(video_rollback_loopback PROPERTIES TIMEOUT 90)
        add_test(NAME media_loopback COMMAND lr_peer)
        set_tests_properties(media_loopback PROPERTIES TIMEOUT 30)
        add_executable(lr_fast_input_tests Test/LanRemote/Integration/FastInput.cpp)
        target_link_libraries(lr_fast_input_tests PRIVATE lr_media)
        add_test(NAME fast_input_loopback COMMAND lr_fast_input_tests)
        set_tests_properties(fast_input_loopback PROPERTIES TIMEOUT 30 LABELS isolated)
        add_executable(lr_extended_host_tests Test/LanRemote/Integration/ExtendedHost.cpp)
        target_include_directories(lr_extended_host_tests PRIVATE Include/LanRemote/Platform/Windows/Detail)
        target_link_libraries(lr_extended_host_tests PRIVATE lr_runtime)
        add_test(NAME extended_host_modules COMMAND lr_extended_host_tests)
        set_tests_properties(extended_host_modules PROPERTIES TIMEOUT 30)
        add_executable(lr_phone_window_tests Test/LanRemote/Integration/PhoneWindow.cpp)
        target_link_libraries(lr_phone_window_tests PRIVATE lr_phone_control)
        add_test(NAME phone_window_properties COMMAND lr_phone_window_tests)
        set_tests_properties(phone_window_properties PROPERTIES TIMEOUT 45 LABELS isolated)
        add_executable(lr_phone_latency EXCLUDE_FROM_ALL Test/LanRemote/Integration/PhoneLatency/PhoneLatency.cpp)
        target_compile_definitions(lr_phone_latency PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
        target_link_libraries(lr_phone_latency PRIVATE lr_phone_control)
        add_executable(lr_phone_udp_tests Test/LanRemote/Integration/PhoneUdp.cpp)
        target_link_libraries(lr_phone_udp_tests PRIVATE lr_phone_control)
        add_test(NAME phone_udp_loopback COMMAND lr_phone_udp_tests)
        set_tests_properties(phone_udp_loopback PROPERTIES TIMEOUT 15)
        add_executable(lr_phone_video_tests Test/LanRemote/Integration/PhoneVideo.cpp)
        target_include_directories(lr_phone_video_tests PRIVATE Include/LanRemote/PhoneControl/Detail)
        target_include_directories(lr_phone_video_tests SYSTEM PRIVATE
            "${LR_GST_ROOT}/include/gstreamer-1.0" "${LR_GST_ROOT}/include/glib-2.0"
            "${LR_GST_ROOT}/lib/glib-2.0/include")
        target_link_libraries(lr_phone_video_tests PRIVATE lr_phone_control)
        add_test(NAME phone_video_queue COMMAND lr_phone_video_tests)
        set_tests_properties(phone_video_queue PROPERTIES TIMEOUT 15)
        add_executable(lr_direct_lan_tests Test/LanRemote/Integration/DirectLanBenchmark.cpp)
        target_link_libraries(lr_direct_lan_tests PRIVATE lr_media lr_desktop)
        add_test(NAME direct_lan_engine COMMAND lr_direct_lan_tests --synthetic)
        set_tests_properties(direct_lan_engine PROPERTIES TIMEOUT 30)
    endif()
endif()
