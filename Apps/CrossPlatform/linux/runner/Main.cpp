#include "WorkspaceBridge.hpp"

#include "generated_plugin_registrant.h"

namespace
{

    struct Application
    {
        char** DartArgs;
        GtkWindow* Window = nullptr;
        std::unique_ptr<lanremote::WorkspaceBridge> Bridge;
    };

    void Activate(GtkApplication* App, gpointer Data)
    {
        auto& State = *static_cast<Application*>(Data);
        if (State.Window)
        {
            if (gtk_widget_get_visible(GTK_WIDGET(State.Window)))
                gtk_window_present(State.Window);
            return;
        }
        State.Window = GTK_WINDOW(gtk_application_window_new(App));
        gtk_window_set_title(State.Window, "LanRemote");
        gtk_window_set_default_size(State.Window, 1080, 720);
        g_autoptr(FlDartProject) Project = fl_dart_project_new();
        fl_dart_project_set_dart_entrypoint_arguments(Project, State.DartArgs);
        auto* View = fl_view_new(Project);
        GdkRGBA Background{};
        gdk_rgba_parse(&Background, "#f8f7f3");
        fl_view_set_background_color(View, &Background);
        gtk_container_add(GTK_CONTAINER(State.Window), GTK_WIDGET(View));
        State.Bridge = std::make_unique<lanremote::WorkspaceBridge>(View, State.Window);
        g_signal_connect(State.Window, "delete-event",
            G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer P) -> gboolean
                {
                    static_cast<Application*>(P)->Bridge->Close();
                    return TRUE;
                }),
            &State);
        g_signal_connect(View, "first-frame",
            G_CALLBACK(
                +[](FlView* View, gpointer) { gtk_widget_show(gtk_widget_get_toplevel(GTK_WIDGET(View))); }),
            nullptr);
        gtk_widget_show(GTK_WIDGET(View));
        gtk_widget_realize(GTK_WIDGET(View));
        fl_register_plugins(FL_PLUGIN_REGISTRY(View));
        gtk_widget_grab_focus(GTK_WIDGET(View));
    }

} // namespace

int main(int, char** argv)
{
    g_set_prgname(APPLICATION_ID);
    g_set_application_name("LanRemote");
    // One writer per desktop session for the user's keyring profile.
    g_autoptr(GtkApplication) App = gtk_application_new(APPLICATION_ID, static_cast<GApplicationFlags>(0));
    Application State{argv + 1, nullptr, nullptr};
    g_signal_connect(App, "activate", G_CALLBACK(Activate), &State);
    const int Status = g_application_run(G_APPLICATION(App), 1, argv);
    // SystemNavigator.pop can quit GApplication without sending a window delete event.
    if (State.Bridge)
    {
        State.Bridge->Close();
        while (!State.Bridge->Stopped())
            g_main_context_iteration(nullptr, TRUE);
    }
    return Status;
}
