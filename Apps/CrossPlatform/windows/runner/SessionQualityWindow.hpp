#pragma once

#include "Win32Window.hpp"

#include <flutter/event_channel.h>
#include <flutter/flutter_view_controller.h>
#include <flutter/method_channel.h>
#include <flutter/standard_method_codec.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>

// Hosts the settings view inside the active remote session.
class SessionQualityWindow final : public Win32Window
{
public:
    using Value = flutter::EncodableValue;
    using Snapshot = std::function<Value()>;
    using Apply = std::function<void(std::string_view, const Value*)>;

    SessionQualityWindow(HWND Owner, const std::filesystem::path& Assets, std::uint64_t Generation, bool Dark,
        bool Displays, Snapshot Snapshot, Apply Apply, std::function<void(HWND, bool)> SetPanel);
    ~SessionQualityWindow() override;

    bool Open();
    void Focus();
    void Publish();

protected:
    bool OnCreate() override;
    void OnDestroy() override;
    LRESULT MessageHandler(HWND Window, UINT Message, WPARAM Wparam, LPARAM Lparam) noexcept override;

private:
    HWND Owner;
    HWND Tool = nullptr;
    bool DarkTheme = false;
    bool Displays;
    bool PanelEngaged = false;
    bool Closing_ = false;
    std::shared_ptr<std::atomic_bool> Alive_ = std::make_shared<std::atomic_bool>(true);
    flutter::DartProject Project;
    Snapshot ReadSnapshot;
    Apply ApplyCommand;
    std::function<void(HWND, bool)> SetLocalPanel;
    std::unique_ptr<flutter::FlutterViewController> Controller;
    std::unique_ptr<flutter::MethodChannel<Value>> Commands;
    std::unique_ptr<flutter::EventChannel<Value>> Events;
    std::unique_ptr<flutter::EventSink<Value>> Sink;
    std::optional<Value> LastSnapshot;
};
