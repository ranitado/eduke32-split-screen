// UWP / Xbox entry point.
//
// SDL's WinRT backend owns the CoreApplication/CoreWindow lifecycle; it calls
// SDL_main() (the engine's main() in sdlayer.cpp, renamed by SDL_main.h) on
// its own thread once the window is ready.
//
// This is the only file compiled with /ZW (C++/CX); everything else is plain C/C++.

#include "SDL2/SDL_main.h"
#include <wrl.h>

#if !defined(__cplusplus_winrt)
#error uwp_main.cpp must be compiled with /ZW (CompileAsWinRT=true).
#endif

#pragma warning(disable : 4447) // 'main' signature found without threading model
#pragma comment(lib, "runtimeobject.lib")

#include <string>

static std::string uwp_utf8(Platform::String ^ s)
{
    if (s == nullptr || s->Length() == 0)
        return std::string();
    int const len = WideCharToMultiByte(CP_UTF8, 0, s->Data(), (int)s->Length(), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s->Data(), (int)s->Length(), &out[0], len, nullptr, nullptr);
    return out;
}

// Paths for the engine (declared in source/build/include/compat.h).
extern "C" char const *uwp_get_local_folder(void)
{
    static std::string path = uwp_utf8(Windows::Storage::ApplicationData::Current->LocalFolder->Path);
    return path.empty() ? nullptr : path.c_str();
}

extern "C" char const *uwp_get_install_folder(void)
{
    static std::string path = uwp_utf8(Windows::ApplicationModel::Package::Current->InstalledLocation->Path);
    return path.empty() ? nullptr : path.c_str();
}

// Same rule SDL-uwp-gl (uwp_get_width/height, used for the window size) and Mesa-UWP
// (GetClientRect shim, used for the GL framebuffer size) follow, so the engine renders
// at exactly the size of the surface it draws to:
//  - Xbox: the console's current HDMI output mode, in raw pixels;
//  - elsewhere: the CoreWindow bounds scaled by the display's resolution scale.
// Refresh rate of the HDMI output mode, captured by uwp_get_screen_size() (Xbox only;
// 0 when unknown). SDL's WinRT display modes don't carry a reliable rate.
static double uwp_refresh_rate;

extern "C" double uwp_get_refresh_rate(void)
{
    return uwp_refresh_rate;
}

// WinRT display objects may only be touched on the UI thread, hence the dispatcher
// round trip (the engine already runs on that thread, so it just runs inline).
extern "C" int uwp_get_screen_size(int *w, int *h)
{
    using namespace Windows::UI::Core;

    int rw = 0, rh = 0;
    volatile bool finished = false;

    auto work = ref new DispatchedHandler([&rw, &rh, &finished]() {
        try
        {
            auto const family = Windows::System::Profile::AnalyticsInfo::VersionInfo->DeviceFamily;
            if (family == L"Windows.Xbox")
            {
                auto const hdi = Windows::Graphics::Display::Core::HdmiDisplayInformation::GetForCurrentView();
                if (hdi)
                {
                    auto const mode = hdi->GetCurrentDisplayMode();
                    rw = (int)mode->ResolutionWidthInRawPixels;
                    rh = (int)mode->ResolutionHeightInRawPixels;
                    uwp_refresh_rate = mode->RefreshRate;
                }
            }

            if (rw <= 0 || rh <= 0)
            {
                float const scale = (float)Windows::Graphics::Display::DisplayInformation::GetForCurrentView()->ResolutionScale / 100.f;
                auto const bounds = CoreWindow::GetForCurrentThread()->Bounds;
                rw = (int)(bounds.Width * scale);
                rh = (int)(bounds.Height * scale);
            }
        }
        catch (Platform::Exception ^)
        {
            rw = rh = 0;
        }
        finished = true;
    });

    try
    {
        Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher->RunAsync(CoreDispatcherPriority::Normal, work);
    }
    catch (Platform::Exception ^)
    {
        return 0;
    }

    CoreWindow ^ const current = CoreWindow::GetForCurrentThread();
    while (!finished)
    {
        if (current)
            current->Dispatcher->ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
        else
            SwitchToThread();
    }

    if (rw <= 0 || rh <= 0)
        return 0;

    *w = rw;
    *h = rh;
    return 1;
}

// UWP apps can't start processes, so "relaunch the exe" becomes "ask the system to
// restart this app". Returns 1 if the restart was accepted: the system then closes the
// app and starts it again (no launch arguments; callers pass state through a file).
extern "C" int uwp_request_restart(void)
{
    using namespace Windows::ApplicationModel::Core;
    using namespace Windows::Foundation;

    volatile bool finished = false;
    AppRestartFailureReason reason = AppRestartFailureReason::Other;

    try
    {
        auto op = CoreApplication::RequestRestartAsync(L"");
        op->Completed = ref new AsyncOperationCompletedHandler<AppRestartFailureReason>(
            [&reason, &finished](IAsyncOperation<AppRestartFailureReason> ^ o, AsyncStatus status) {
                if (status == AsyncStatus::Completed)
                    reason = o->GetResults();
                finished = true;
            });
    }
    catch (Platform::Exception ^)
    {
        return 0;
    }

    // Blocking .get() isn't allowed on the UI thread; pump its events instead.
    Windows::UI::Core::CoreWindow ^ const current = Windows::UI::Core::CoreWindow::GetForCurrentThread();
    while (!finished)
    {
        if (current)
            current->Dispatcher->ProcessEvents(Windows::UI::Core::CoreProcessEventsOption::ProcessAllIfPresent);
        else
            SwitchToThread();
    }

    return reason == AppRestartFailureReason::RestartPending;
}

// Runs on the CoreWindow thread once SDL has set up the app, then hands over to the engine.
static int SDLCALL uwp_entry(int argc, char *argv[])
{
    // On Xbox, UWP views are inset by the TV "safe area" unless told otherwise;
    // games draw to the whole screen and keep their HUD inside it themselves.
    try
    {
        Windows::UI::ViewManagement::ApplicationView::GetForCurrentView()->SetDesiredBoundsMode(
            Windows::UI::ViewManagement::ApplicationViewBoundsMode::UseCoreWindow);
    }
    catch (Platform::Exception ^)
    {
    }

    return SDL_main(argc, argv);
}

int CALLBACK WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    return SDL_WinRTRunApp(uwp_entry, NULL);
}
