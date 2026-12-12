#include "main_frame.hpp"

#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/listctrl.h>
#include <wx/msgdlg.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/statline.h>
#include <wx/stattext.h>
#include <wx/settings.h>
#include <wx/string.h>
#include <wx/textctrl.h>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <utility>

namespace airspool::gui {
namespace {

wxDEFINE_EVENT(control_result_event, wxThreadEvent);
wxDEFINE_EVENT(log_result_event, wxThreadEvent);

struct LogFetchResult {
    bool success{false};
    bool cleared{false};
    std::string text;
    std::string error;
};

wxString error_text(const char* value) {
    return wxString::From8BitData(value);
}

void show_about(wxWindow* parent) {
    wxDialog dialog(parent, wxID_ANY, "About AirSpool");
    auto* content = new wxBoxSizer(wxVERTICAL);
    const int margin = dialog.FromDIP(16);
    const int spacing = dialog.FromDIP(8);
    auto* title = new wxStaticText(&dialog, wxID_ANY, "AirSpool");
    title->SetFont(title->GetFont().Larger().Bold());
    content->Add(title, 0, wxBOTTOM, spacing);
    const wxString architecture = sizeof(void*) == 8 ? "x64" : "Win32";
    content->Add(
        new wxStaticText(
            &dialog, wxID_ANY, "Version " AIRSPOOL_VERSION "  |  " + architecture),
        0, wxBOTTOM, margin);
    content->Add(
        new wxStaticText(
            &dialog, wxID_ANY,
            "Share Windows printers over IPP and AirPrint\n"
            "on a trusted local network."),
        0, wxBOTTOM, margin);
    content->Add(new wxStaticLine(&dialog), 0, wxEXPAND | wxBOTTOM, margin);
    content->Add(
        new wxStaticText(
            &dialog, wxID_ANY,
            "AirSpool is licensed under Apache License 2.0.\n"
            "Built with wxWidgets, PDFium and mDNSResponder."),
        0, wxBOTTOM, margin);
    content->Add(dialog.CreateButtonSizer(wxOK), 0, wxEXPAND);

    auto* root = new wxBoxSizer(wxVERTICAL);
    root->Add(content, 1, wxEXPAND | wxALL, margin);
    dialog.SetSizerAndFit(root);
    dialog.CentreOnParent();
    dialog.ShowModal();
}

bool same_printers(
    const std::vector<PrinterInfo>& left,
    const std::vector<PrinterInfo>& right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].name != right[index].name ||
            left[index].driver_name != right[index].driver_name ||
            left[index].port_name != right[index].port_name ||
            left[index].is_default != right[index].is_default) {
            return false;
        }
    }
    return true;
}

}  // namespace

class LoggingWindow final : public wxFrame {
public:
    explicit LoggingWindow(wxWindow* parent)
        : wxFrame(
              parent,
              wxID_ANY,
              "AirSpool Logging",
              wxDefaultPosition,
              wxSize(920, 560),
              wxDEFAULT_FRAME_STYLE | wxFRAME_FLOAT_ON_PARENT),
          timer_(this) {
        SetMinSize(wxSize(680, 380));
        auto* panel = new wxPanel(this);
        auto* root = new wxBoxSizer(wxVERTICAL);
        log_text_ = new wxTextCtrl(
            panel,
            wxID_ANY,
            wxEmptyString,
            wxDefaultPosition,
            wxDefaultSize,
            wxTE_MULTILINE | wxTE_READONLY |
                wxTE_RICH2 | wxTE_DONTWRAP);
        log_text_->SetFont(
            wxFontInfo(10)
                .Family(wxFONTFAMILY_TELETYPE)
                .FaceName("Consolas"));
        root->Add(log_text_, 1, wxEXPAND | wxALL, 12);

        auto* controls = new wxBoxSizer(wxHORIZONTAL);
        auto* refresh =
            new wxButton(panel, wxID_REFRESH, "Refresh");
        auto* clear =
            new wxButton(panel, wxID_CLEAR, "Clear");
        auto_scroll_ =
            new wxCheckBox(panel, wxID_ANY, "Auto-scroll");
        auto_scroll_->SetValue(true);
        status_ = new wxStaticText(
            panel,
            wxID_ANY,
            "Showing the latest 512 KiB");
        auto* close =
            new wxButton(panel, wxID_CLOSE, "Close");
        controls->Add(refresh, 0, wxRIGHT, 12);
        controls->Add(clear, 0, wxRIGHT, 12);
        controls->Add(
            auto_scroll_,
            0,
            wxALIGN_CENTER_VERTICAL | wxRIGHT,
            12);
        controls->Add(
            status_,
            1,
            wxALIGN_CENTER_VERTICAL | wxRIGHT,
            12);
        controls->Add(close, 0);
        root->Add(
            controls,
            0,
            wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM,
            12);
        panel->SetSizer(root);

        refresh->Bind(
            wxEVT_BUTTON,
            [this](wxCommandEvent&) { RequestRefresh(); });
        clear->Bind(
            wxEVT_BUTTON,
            [this](wxCommandEvent&) {
                if (wxMessageBox(
                        "Clear the current AirSpool log file?",
                        "AirSpool Logging",
                        wxYES_NO | wxNO_DEFAULT | wxICON_WARNING,
                        this) == wxYES) {
                    RequestClear();
                }
            });
        close->Bind(
            wxEVT_BUTTON,
            [this](wxCommandEvent&) {
                timer_.Stop();
                Hide();
            });
        Bind(
            wxEVT_TIMER,
            [this](wxTimerEvent&) { RequestRefresh(); });
        Bind(
            wxEVT_CLOSE_WINDOW,
            [this](wxCloseEvent& event) {
                timer_.Stop();
                Hide();
                event.Veto();
            });
        Bind(
            log_result_event,
            [this](wxThreadEvent& event) {
                const auto result =
                    event.GetPayload<std::shared_ptr<LogFetchResult>>();
                if (!result->success) {
                    status_->SetLabel(
                        "Unable to read logs: " +
                        error_text(result->error.c_str()));
                    return;
                }
                const wxString visible_logs = wxString::FromUTF8(
                    result->text.data(), result->text.size());
                log_text_->ChangeValue(visible_logs);
                if (auto_scroll_->GetValue()) {
                    log_text_->SetInsertionPointEnd();
                }
                const std::string status =
                    result->cleared
                    ? "Log cleared; " +
                        std::to_string(result->text.size()) +
                        " bytes now"
                    : std::to_string(result->text.size()) +
                        " bytes, updated now";
                status_->SetLabel(wxString::FromUTF8(status));
            });

        worker_ = std::thread([this]() { WorkerLoop(); });
    }

    ~LoggingWindow() override {
        timer_.Stop();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        condition_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
        DeletePendingEvents();
    }

    void Open() {
        Show(true);
        Raise();
        timer_.Start(1000);
        RequestRefresh();
    }

private:
    void RequestRefresh() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || refresh_pending_) {
                return;
            }
            refresh_pending_ = true;
        }
        condition_.notify_one();
    }

    void RequestClear() {
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                return;
            }
            clear_pending_ = true;
            if (!refresh_pending_) {
                refresh_pending_ = true;
                notify = true;
            }
        }
        if (notify) {
            condition_.notify_one();
        }
    }

    void WorkerLoop() noexcept {
        for (;;) {
            bool clear_requested = false;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [this]() {
                    return stopping_ || refresh_pending_;
                });
                if (stopping_) {
                    return;
                }
                clear_requested = clear_pending_;
                clear_pending_ = false;
            }
            auto result = std::make_shared<LogFetchResult>();
            try {
                if (clear_requested) {
                    control_client_.clear_logs();
                    result->cleared = true;
                }
                result->text = control_client_.get_logs();
                result->success = true;
            } catch (const std::exception& error) {
                result->error = error.what();
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                refresh_pending_ = clear_pending_;
                if (stopping_) {
                    return;
                }
            }
            auto* event = new wxThreadEvent(log_result_event);
            event->SetPayload(result);
            wxQueueEvent(this, event);
        }
    }

    ControlClient control_client_;
    wxTimer timer_;
    wxTextCtrl* log_text_{nullptr};
    wxCheckBox* auto_scroll_{nullptr};
    wxStaticText* status_{nullptr};
    std::mutex mutex_;
    std::condition_variable condition_;
    std::thread worker_;
    bool stopping_{false};
    bool refresh_pending_{false};
    bool clear_pending_{false};
};

MainFrame::MainFrame()
    : wxFrame(
          nullptr,
          wxID_ANY,
          "AirSpool",
          wxDefaultPosition,
          wxSize(880, 600)),
      timer_(this),
      printer_list_(nullptr),
      share_checkbox_(nullptr),
      reset_identity_button_(nullptr),
      port_control_(nullptr),
      log_level_control_(nullptr),
      save_settings_button_(nullptr),
      service_status_text_(nullptr),
      start_service_button_(nullptr),
      stop_service_button_(nullptr),
      restart_service_button_(nullptr),
      logging_button_(nullptr),
      logging_window_(nullptr) {
    SetMinSize(wxSize(720, 500));
    auto* panel = new wxPanel(this);
    wxFont interface_font =
        wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    if (interface_font.IsOk() &&
        interface_font.GetPointSize() < 10) {
        interface_font.SetPointSize(10);
    }
    if (interface_font.IsOk()) {
        SetFont(interface_font);
        panel->SetFont(interface_font);
    }
    auto* root_sizer = new wxBoxSizer(wxVERTICAL);
    root_sizer->Add(
        new wxStaticText(panel, wxID_ANY, "Windows printers"),
        0,
        wxLEFT | wxTOP | wxRIGHT,
        12);

    printer_list_ = new wxListCtrl(
        panel,
        wxID_ANY,
        wxDefaultPosition,
        wxDefaultSize,
        wxLC_REPORT | wxLC_SINGLE_SEL);
    printer_list_->InsertColumn(0, "Name", wxLIST_FORMAT_LEFT, 220);
    printer_list_->InsertColumn(1, "Driver", wxLIST_FORMAT_LEFT, 280);
    printer_list_->InsertColumn(2, "Port", wxLIST_FORMAT_LEFT, 150);
    printer_list_->InsertColumn(3, "Default", wxLIST_FORMAT_LEFT, 80);
    root_sizer->Add(printer_list_, 1, wxEXPAND | wxALL, 12);

    auto* actions = new wxBoxSizer(wxHORIZONTAL);
    auto* refresh_button = new wxButton(panel, wxID_REFRESH, "Refresh");
    share_checkbox_ =
        new wxCheckBox(panel, wxID_ANY, "Share via AirPrint");
    reset_identity_button_ =
        new wxButton(
            panel,
            wxID_ANY,
            "Reset AirPrint identity");
    actions->Add(refresh_button, 0, wxRIGHT, 12);
    actions->Add(
        share_checkbox_,
        0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT,
        12);
    actions->Add(reset_identity_button_, 0);
    auto* about_button = new wxButton(panel, wxID_ABOUT, "About");
    actions->AddStretchSpacer();
    actions->Add(about_button, 0);
    root_sizer->Add(actions, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);

    auto* settings = new wxBoxSizer(wxHORIZONTAL);
    settings->Add(
        new wxStaticText(panel, wxID_ANY, "Listen port"),
        0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT,
        6);
    port_control_ = new wxSpinCtrl(
        panel,
        wxID_ANY,
        wxEmptyString,
        wxDefaultPosition,
        wxSize(100, -1),
        wxSP_ARROW_KEYS,
        1,
        65535,
        631);
    settings->Add(port_control_, 0, wxRIGHT, 16);
    settings->Add(
        new wxStaticText(panel, wxID_ANY, "Log level"),
        0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT,
        6);
    log_level_control_ = new wxChoice(panel, wxID_ANY);
    for (const char* level : {"Error", "Warning", "Info", "Debug", "Trace"}) {
        log_level_control_->Append(level);
    }
    settings->Add(log_level_control_, 0, wxRIGHT, 16);
    save_settings_button_ =
        new wxButton(panel, wxID_SAVE, "Save settings");
    settings->Add(save_settings_button_, 0);
    root_sizer->Add(settings, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);

    auto* service_controls = new wxBoxSizer(wxHORIZONTAL);
    service_controls->Add(
        new wxStaticText(panel, wxID_ANY, "Service"),
        0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT,
        6);
    service_status_text_ =
        new wxStaticText(panel, wxID_ANY, "Checking...");
    service_controls->Add(
        service_status_text_,
        0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT,
        16);
    start_service_button_ =
        new wxButton(panel, wxID_ANY, "Start service");
    stop_service_button_ =
        new wxButton(panel, wxID_ANY, "Stop service");
    restart_service_button_ =
        new wxButton(panel, wxID_ANY, "Restart service");
    logging_button_ =
        new wxButton(panel, wxID_ANY, "Logging");
    service_controls->Add(start_service_button_, 0, wxRIGHT, 8);
    service_controls->Add(stop_service_button_, 0, wxRIGHT, 8);
    service_controls->Add(restart_service_button_, 0, wxRIGHT, 8);
    service_controls->Add(logging_button_, 0);
    root_sizer->Add(
        service_controls,
        0,
        wxLEFT | wxRIGHT | wxBOTTOM,
        12);

    panel->SetSizer(root_sizer);
    CreateStatusBar();
    refresh_button->Bind(wxEVT_BUTTON, &MainFrame::OnRefresh, this);
    about_button->Bind(
        wxEVT_BUTTON, [this](wxCommandEvent&) { show_about(this); });
    printer_list_->Bind(
        wxEVT_LIST_ITEM_SELECTED, &MainFrame::OnPrinterSelected, this);
    printer_list_->Bind(
        wxEVT_LIST_ITEM_DESELECTED, &MainFrame::OnPrinterDeselected, this);
    share_checkbox_->Bind(
        wxEVT_CHECKBOX, &MainFrame::OnShareChanged, this);
    reset_identity_button_->Bind(
        wxEVT_BUTTON,
        &MainFrame::OnResetPrinterIdentity,
        this);
    save_settings_button_->Bind(
        wxEVT_BUTTON, &MainFrame::OnSaveSettings, this);
    start_service_button_->Bind(
        wxEVT_BUTTON, &MainFrame::OnStartService, this);
    stop_service_button_->Bind(
        wxEVT_BUTTON, &MainFrame::OnStopService, this);
    restart_service_button_->Bind(
        wxEVT_BUTTON, &MainFrame::OnRestartService, this);
    logging_button_->Bind(
        wxEVT_BUTTON, &MainFrame::OnShowLogging, this);
    Bind(wxEVT_TIMER, &MainFrame::OnTimer, this);
    Bind(control_result_event, &MainFrame::OnControlResult, this);

    SetMutationControlsEnabled(false);
    UpdateServiceControls();
    SetStatusText("Connecting to AirSpool service...");
    worker_ = std::thread([this]() { WorkerLoop(); });
    QueueWork({WorkKind::refresh_state, {}, {}});
    timer_.Start(2000);
    Centre();
}

MainFrame::~MainFrame() {
    timer_.Stop();
    {
        std::lock_guard<std::mutex> lock(work_mutex_);
        worker_stopping_ = true;
        work_queue_.clear();
    }
    work_condition_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    DeletePendingEvents();
}

void MainFrame::QueueWork(WorkItem work) {
    {
        std::lock_guard<std::mutex> lock(work_mutex_);
        if (worker_stopping_) {
            return;
        }
        if (work.kind == WorkKind::refresh_state) {
            if (refresh_queued_) {
                return;
            }
            refresh_queued_ = true;
        }
        work_queue_.push_back(std::move(work));
    }
    work_condition_.notify_one();
}

void MainFrame::WorkerLoop() {
    for (;;) {
        WorkItem work;
        {
            std::unique_lock<std::mutex> lock(work_mutex_);
            work_condition_.wait(lock, [this]() {
                return worker_stopping_ || !work_queue_.empty();
            });
            if (worker_stopping_) {
                return;
            }
            work = std::move(work_queue_.front());
            work_queue_.pop_front();
        }

        auto result = std::make_shared<WorkResult>();
        result->kind = work.kind;
        try {
            result->service_state = query_airspool_service_state();
            switch (work.kind) {
                case WorkKind::refresh_state:
                    break;
                case WorkKind::refresh_printers:
                    control_client_.refresh_printers();
                    break;
                case WorkKind::set_printer_shared:
                    control_client_.set_printer_shared(work.share);
                    break;
                case WorkKind::reset_printer_identity:
                    control_client_.reset_printer_identity(
                        work.printer_name);
                    break;
                case WorkKind::update_settings:
                    control_client_.update_settings(work.settings);
                    break;
                case WorkKind::start_service:
                case WorkKind::stop_service:
                case WorkKind::restart_service:
                    control_airspool_service(work.service_action);
                    result->service_state =
                        query_airspool_service_state();
                    break;
            }
            const bool pipe_operation =
                work.kind == WorkKind::refresh_printers ||
                work.kind == WorkKind::set_printer_shared ||
                work.kind == WorkKind::reset_printer_identity ||
                work.kind == WorkKind::update_settings;
            if (result->service_state == AirSpoolServiceState::running ||
                pipe_operation) {
                result->state = control_client_.get_state();
                result->has_control_state = true;
            } else if (work.kind == WorkKind::refresh_state) {
                try {
                    result->state = control_client_.get_state();
                    result->has_control_state = true;
                    result->service_state =
                        AirSpoolServiceState::console_running;
                } catch (const std::exception&) {
                }
            }
            result->success = true;
        } catch (const ServiceControlError& error) {
            result->error = error.what();
            result->needs_elevation =
                error.code().value() == ERROR_ACCESS_DENIED;
            try {
                result->service_state = query_airspool_service_state();
            } catch (const std::exception&) {
            }
        } catch (const std::exception& error) {
            result->error = error.what();
            try {
                result->service_state = query_airspool_service_state();
            } catch (const std::exception&) {
            }
        }

        {
            std::lock_guard<std::mutex> lock(work_mutex_);
            if (work.kind == WorkKind::refresh_state) {
                refresh_queued_ = false;
            }
            if (worker_stopping_) {
                return;
            }
        }
        auto* event = new wxThreadEvent(control_result_event);
        event->SetPayload(result);
        wxQueueEvent(this, event);
    }
}

void MainFrame::ApplyState(ControlState state) {
    std::wstring selected_name;
    if (selected_printer_ >= 0 &&
        static_cast<std::size_t>(selected_printer_) < printers_.size()) {
        selected_name = printers_[static_cast<std::size_t>(selected_printer_)].name;
    }
    const bool list_changed = !same_printers(printers_, state.printers);
    const bool settings_changed = !service_available_ ||
        state_.config.listen_port != state.config.listen_port ||
        state_.config.log_level != state.config.log_level;

    state_ = std::move(state);
    printers_ = state_.printers;
    service_available_ = true;
    if (settings_changed) {
        port_control_->SetValue(state_.config.listen_port);
        log_level_control_->SetSelection(
            static_cast<int>(state_.config.log_level));
    }
    if (list_changed) {
        PopulatePrinterList(selected_name);
    } else {
        RefreshSelectionControls();
    }
    if (printers_.empty()) {
        SetStatusText("No Windows printers detected.");
    } else if (printers_.size() == 1) {
        SetStatusText("1 Windows printer detected.");
    } else {
        SetStatusText(wxString::Format(
            "%llu Windows printers detected.",
            static_cast<unsigned long long>(printers_.size())));
    }
    SetMutationControlsEnabled(!mutation_pending_);
}

void MainFrame::UpdateServiceControls() {
    service_status_text_->SetLabel(
        wxString::FromUTF8(service_state_name(service_state_)));
    const bool transition =
        service_state_ == AirSpoolServiceState::start_pending ||
        service_state_ == AirSpoolServiceState::stop_pending;
    const bool controls_enabled = !mutation_pending_ && !transition;
    start_service_button_->Enable(
        controls_enabled &&
        (service_state_ == AirSpoolServiceState::stopped ||
         service_state_ == AirSpoolServiceState::not_installed));
    stop_service_button_->Enable(
        controls_enabled &&
        (service_state_ == AirSpoolServiceState::running ||
         service_state_ == AirSpoolServiceState::paused));
    restart_service_button_->Enable(
        !mutation_pending_ &&
        (service_state_ == AirSpoolServiceState::running ||
         service_state_ == AirSpoolServiceState::paused ||
         service_state_ == AirSpoolServiceState::stop_pending));
    logging_button_->Enable(
        !mutation_pending_ && service_available_);
}

void MainFrame::QueueServiceAction(
    WorkKind kind,
    AirSpoolServiceAction action) {
    if (mutation_pending_) {
        return;
    }
    WorkItem work;
    work.kind = kind;
    work.service_action = action;
    mutation_pending_ = true;
    SetMutationControlsEnabled(false);
    UpdateServiceControls();
    QueueWork(std::move(work));
}

void MainFrame::PopulatePrinterList(const std::wstring& selected_name) {
    selected_printer_ = -1;
    printer_list_->Freeze();
    printer_list_->DeleteAllItems();
    for (const PrinterInfo& printer : printers_) {
        const long row = printer_list_->InsertItem(
            printer_list_->GetItemCount(), wxString(printer.name));
        printer_list_->SetItem(row, 1, wxString(printer.driver_name));
        printer_list_->SetItem(row, 2, wxString(printer.port_name));
        printer_list_->SetItem(row, 3, printer.is_default ? "Yes" : "No");
        if (!selected_name.empty() && printer.name == selected_name) {
            selected_printer_ = row;
            printer_list_->SetItemState(
                row,
                wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED,
                wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED);
        }
    }
    printer_list_->Thaw();
    RefreshSelectionControls();
}

void MainFrame::RefreshSelectionControls() {
    const bool has_selection = service_available_ && !mutation_pending_ &&
        selected_printer_ >= 0 &&
        static_cast<std::size_t>(selected_printer_) < printers_.size();
    share_checkbox_->Enable(has_selection);
    reset_identity_button_->Enable(has_selection);
    if (!has_selection) {
        share_checkbox_->SetValue(false);
        reset_identity_button_->Enable(false);
        return;
    }
    const std::wstring& queue =
        printers_[static_cast<std::size_t>(selected_printer_)].name;
    const auto configured = std::find_if(
        state_.config.printers.begin(),
        state_.config.printers.end(),
        [&queue](const SharedPrinterConfig& printer) {
            return printer.queue_name == queue;
        });
    const bool shared =
        configured != state_.config.printers.end() &&
        configured->enabled;
    share_checkbox_->SetValue(shared);
    reset_identity_button_->Enable(shared);
}

void MainFrame::SetMutationControlsEnabled(bool enabled) {
    const bool active = enabled && service_available_ && !mutation_pending_;
    port_control_->Enable(active);
    log_level_control_->Enable(active);
    save_settings_button_->Enable(active);
    RefreshSelectionControls();
    UpdateServiceControls();
}

void MainFrame::ShowError(const char* message) {
    wxMessageBox(error_text(message), "AirSpool", wxOK | wxICON_ERROR, this);
}

void MainFrame::OnControlResult(wxThreadEvent& event) {
    const auto result = event.GetPayload<std::shared_ptr<WorkResult>>();
    const bool mutation = result->kind != WorkKind::refresh_state;
    if (mutation) {
        mutation_pending_ = false;
    }
    service_state_ = result->service_state;

    if (result->needs_elevation) {
        AirSpoolServiceAction action = AirSpoolServiceAction::start;
        if (result->kind == WorkKind::stop_service) {
            action = AirSpoolServiceAction::stop;
        } else if (result->kind == WorkKind::restart_service) {
            action = AirSpoolServiceAction::restart;
        }
        try {
            launch_elevated_service_control(action);
            SetStatusText(
                "Waiting for elevated service control to complete...");
        } catch (const std::exception& error) {
            ShowError(error.what());
        }
        UpdateServiceControls();
        QueueWork({WorkKind::refresh_state, {}, {}});
        return;
    }

    if (result->success && result->has_control_state) {
        ApplyState(std::move(result->state));
        UpdateServiceControls();
        return;
    }

    service_available_ = false;
    SetMutationControlsEnabled(false);
    if (service_state_ == AirSpoolServiceState::stopped ||
        service_state_ == AirSpoolServiceState::not_installed) {
        selected_printer_ = -1;
        printers_.clear();
        printer_list_->DeleteAllItems();
    }
    if (service_state_ == AirSpoolServiceState::stopped) {
        SetStatusText("AirSpool service is stopped.");
    } else if (service_state_ == AirSpoolServiceState::not_installed) {
        SetStatusText("AirSpool service is not installed.");
    } else if (
        service_state_ == AirSpoolServiceState::start_pending ||
        service_state_ == AirSpoolServiceState::stop_pending) {
        SetStatusText("Waiting for AirSpool service state transition...");
    } else if (service_state_ == AirSpoolServiceState::running) {
        SetStatusText("AirSpool service is running but not responding.");
    } else {
        SetStatusText("AirSpool service is unavailable.");
    }
    UpdateServiceControls();
    if (mutation && !result->success && !result->error.empty()) {
        ShowError(result->error.c_str());
    }
}

void MainFrame::OnRefresh(wxCommandEvent&) {
    if (mutation_pending_) {
        return;
    }
    mutation_pending_ = true;
    SetMutationControlsEnabled(false);
    QueueWork({WorkKind::refresh_printers, {}, {}});
}

void MainFrame::OnPrinterSelected(wxListEvent& event) {
    selected_printer_ = event.GetIndex();
    RefreshSelectionControls();
}

void MainFrame::OnPrinterDeselected(wxListEvent&) {
    selected_printer_ = -1;
    RefreshSelectionControls();
}

void MainFrame::OnShareChanged(wxCommandEvent&) {
    if (!service_available_ || mutation_pending_ || selected_printer_ < 0 ||
        static_cast<std::size_t>(selected_printer_) >= printers_.size()) {
        return;
    }
    WorkItem work;
    work.kind = WorkKind::set_printer_shared;
    work.share = {
        printers_[static_cast<std::size_t>(selected_printer_)].name,
        share_checkbox_->GetValue()};
    mutation_pending_ = true;
    SetMutationControlsEnabled(false);
    QueueWork(std::move(work));
}


void MainFrame::OnResetPrinterIdentity(wxCommandEvent&) {
    if (!service_available_ || mutation_pending_ ||
        selected_printer_ < 0 ||
        static_cast<std::size_t>(selected_printer_) >=
            printers_.size()) {
        return;
    }
    if (wxMessageBox(
            "Generate a new AirPrint identity for this printer?\n\n"
            "Use this only to clear a stale or conflicting printer "
            "record on Apple devices.",
            "Reset AirPrint identity",
            wxYES_NO | wxNO_DEFAULT | wxICON_WARNING,
            this) != wxYES) {
        return;
    }
    WorkItem work;
    work.kind = WorkKind::reset_printer_identity;
    work.printer_name =
        printers_[static_cast<std::size_t>(
            selected_printer_)].name;
    mutation_pending_ = true;
    SetMutationControlsEnabled(false);
    QueueWork(std::move(work));
}
void MainFrame::OnSaveSettings(wxCommandEvent&) {
    const int selection = log_level_control_->GetSelection();
    if (!service_available_ || mutation_pending_ || selection < 0 ||
        selection > static_cast<int>(LogLevel::trace)) {
        return;
    }
    WorkItem work;
    work.kind = WorkKind::update_settings;
    work.settings = {
        static_cast<std::uint16_t>(port_control_->GetValue()),
        static_cast<LogLevel>(selection)};
    mutation_pending_ = true;
    SetMutationControlsEnabled(false);
    QueueWork(std::move(work));
}

void MainFrame::OnStartService(wxCommandEvent&) {
    QueueServiceAction(
        WorkKind::start_service,
        AirSpoolServiceAction::start);
}

void MainFrame::OnStopService(wxCommandEvent&) {
    QueueServiceAction(
        WorkKind::stop_service,
        AirSpoolServiceAction::stop);
}

void MainFrame::OnRestartService(wxCommandEvent&) {
    QueueServiceAction(
        WorkKind::restart_service,
        AirSpoolServiceAction::restart);
}

void MainFrame::OnShowLogging(wxCommandEvent&) {
    if (logging_window_ == nullptr) {
        logging_window_ = new LoggingWindow(this);
    }
    logging_window_->Open();
}

void MainFrame::OnTimer(wxTimerEvent&) {
    QueueWork({WorkKind::refresh_state, {}, {}});
}

}  // namespace airspool::gui
