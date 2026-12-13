#pragma once

#include <flutter_linux/flutter_linux.h>
#include <memory>

namespace lanremote
{

    class WorkspaceBridge
    {
    public:
        WorkspaceBridge(FlView* View, GtkWindow* Window);
        ~WorkspaceBridge();
        void Close();
        bool Stopped() const;

    private:
        struct State;
        std::unique_ptr<State> Implementation;
    };

} // namespace lanremote
