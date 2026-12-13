#ifndef RUNNER_WIN32_WINDOW_H_
#define RUNNER_WIN32_WINDOW_H_

#include <windows.h>

#include <functional>
#include <memory>
#include <string>

// A class abstraction for a high DPI-aware Win32 Window. Intended to be
// inherited from by classes that wish to specialize with custom
// rendering and input handling
class Win32Window
{
public:
    struct Size
    {
        unsigned int Width;
        unsigned int Height;

        Size(unsigned int Width, unsigned int Height) : Width(Width), Height(Height)
        {
        }
    };

    Win32Window();
    virtual ~Win32Window();

    /// 在主显示器工作区居中创建固定尺寸的工作区窗口。
    /// @param Title 创建期间借用的窗口标题。
    /// @return 原生窗口和内容是否均已创建。
    [[nodiscard]] auto CreateWorkspace(const std::wstring& Title)
        -> bool;
    bool CreateChild(const std::wstring& Title, HWND Parent, const Size& Size, int Id);
    bool CreatePopup(const std::wstring& Title, HWND Owner, const Size& Size);

    // Show the current window. Returns true if the window was successfully shown.
    bool Show();

    // Release OS resources associated with window.
    void Destroy();

    // Inserts |content| into the window tree.
    void SetChildContent(HWND Content);

    // Returns the backing Window handle to enable clients to set icon and other
    // window properties. Returns nullptr if the window has been destroyed.
    HWND GetHandle();

    // If true, closing this window will quit the application.
    void SetQuitOnClose(bool Enabled);

    // Return a RECT representing the bounds of the current client area.
    RECT GetClientArea();

protected:
    // Processes and route salient window messages for mouse handling,
    // size change and DPI. Delegates handling of these to member overloads that
    // inheriting classes can handle.
    virtual LRESULT MessageHandler(HWND Window, UINT const Message, WPARAM const Wparam,
        LPARAM const Lparam) noexcept;

    // Called when CreateAndShow is called, allowing subclass window-related
    // setup. Subclasses should return false if setup fails.
    virtual bool OnCreate();

    // Called when Destroy is called.
    virtual void OnDestroy();

private:
    friend class WindowClassRegistrar;

    // OS callback called by message pump. Handles the WM_NCCREATE message which
    // is passed when the non-client area is being created and enables automatic
    // non-client DPI scaling so that the non-client area automatically
    // responds to changes in DPI. All other messages are handled by
    // MessageHandler.
    static LRESULT CALLBACK WndProc(HWND const Window, UINT const Message, WPARAM const Wparam,
        LPARAM const Lparam) noexcept;

    // Retrieves a class instance pointer for |window|
    static Win32Window* GetThisFromHandle(HWND const Window) noexcept;

    // Update the window frame's theme to match the system theme.
    static void UpdateTheme(HWND const Window);

    bool QuitOnClose = false;

    /// 顶层工作区的物理尺寸，子窗口保留零值并由其宿主排版。
    SIZE WorkspaceSize_{};

    // window handle for top level window.
    HWND WindowHandle = nullptr;

    // window handle for hosted content.
    HWND ChildContent = nullptr;
};

#endif // RUNNER_WIN32_WINDOW_H_
