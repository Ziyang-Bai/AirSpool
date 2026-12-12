#include "main_frame.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <wx/app.h>

#include <cstdint>

namespace {

void enable_high_dpi_rendering() noexcept {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
        return;
    }
    using SetDpiContext = BOOL(WINAPI*)(HANDLE);
    const auto set_context = reinterpret_cast<SetDpiContext>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (set_context != nullptr &&
        set_context(reinterpret_cast<HANDLE>(
            static_cast<std::intptr_t>(-4))) != FALSE) {
        return;
    }
    using SetDpiAware = BOOL(WINAPI*)();
    const auto set_aware = reinterpret_cast<SetDpiAware>(
        GetProcAddress(user32, "SetProcessDPIAware"));
    if (set_aware != nullptr) {
        set_aware();
    }
}

class AirSpoolApp final : public wxApp {
public:
    bool OnInit() override;
};

}  // namespace

wxIMPLEMENT_APP(AirSpoolApp);

bool AirSpoolApp::OnInit() {
    enable_high_dpi_rendering();
    if (!wxApp::OnInit()) {
        return false;
    }

    auto* frame = new airspool::gui::MainFrame();
    frame->Show(true);
    return true;
}
