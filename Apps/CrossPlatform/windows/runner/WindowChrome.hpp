#ifndef RUNNER_WINDOW_CHROME_H_
#define RUNNER_WINDOW_CHROME_H_

#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <windows.h>

#include <optional>

class WindowChrome
{
public:
    WindowChrome(HWND Window, HWND View, flutter::BinaryMessenger* Messenger);
    ~WindowChrome();

    void Enable();
    void ApplyBackdrop();
    bool TransparencyEnabled() const { return TransparencyEnabled_; }
    std::optional<LRESULT> HandleMessage(UINT Message, WPARAM Wparam, LPARAM Lparam);

private:
    using Value = flutter::EncodableValue;

    static LRESULT CALLBACK ViewProc(HWND View, UINT Message, WPARAM Wparam, LPARAM Lparam, UINT_PTR Id,
        DWORD_PTR Context);
    LRESULT HitTest(POINT Point) const;
    void SetHovered(LRESULT Hit);
    void Publish();
    void RunButton(LRESULT Hit);
    Value State() const;

    HWND Window;
    HWND View;
    flutter::MethodChannel<Value> Channel;
    bool Enabled = false;
    bool TransparencyEnabled_ = false;
    int Height = 0;
    int ButtonWidth = 0;
    int LeadingControl = 0;
    int StatusWidth = 0;
    LRESULT Hovered = HTNOWHERE;
    LRESULT Pressed = HTNOWHERE;
    bool TrackingNcMouse_ = false;
};

#endif
