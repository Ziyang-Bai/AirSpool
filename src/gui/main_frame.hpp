#pragma once

#include <airspool/control.hpp>
#include <airspool/service_control.hpp>

#include <wx/frame.h>
#include <wx/timer.h>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class wxButton;
class wxCheckBox;
class wxChoice;
class wxCommandEvent;
class wxListEvent;
class wxListCtrl;
class wxSpinCtrl;
class wxStaticText;
class wxThreadEvent;
class wxTimerEvent;

namespace airspool::gui {
class LoggingWindow;

class MainFrame final : public wxFrame {
public:
    MainFrame();
    ~MainFrame() override;

private:
    enum class WorkKind {
        refresh_state,
        refresh_printers,
        set_printer_shared,
        reset_printer_identity,
        update_settings,
        start_service,
        stop_service,
        restart_service,
    };

    struct WorkItem {
        WorkKind kind{WorkKind::refresh_state};
        ControlPrinterShare share;
        std::wstring printer_name;
        ControlSettings settings;
        AirSpoolServiceAction service_action{
            AirSpoolServiceAction::start};
    };

    struct WorkResult {
        WorkKind kind{WorkKind::refresh_state};
        bool success{false};
        bool has_control_state{false};
        bool needs_elevation{false};
        std::string error;
        AirSpoolServiceState service_state{
            AirSpoolServiceState::unknown};
        ControlState state;
    };

    void QueueWork(WorkItem work);
    void WorkerLoop();
    void ApplyState(ControlState state);
    void UpdateServiceControls();
    void QueueServiceAction(
        WorkKind kind,
        AirSpoolServiceAction action);
    void PopulatePrinterList(const std::wstring& selected_name);
    void RefreshSelectionControls();
    void SetMutationControlsEnabled(bool enabled);
    void ShowError(const char* message);
    void OnControlResult(wxThreadEvent& event);
    void OnRefresh(wxCommandEvent&);
    void OnPrinterSelected(wxListEvent&);
    void OnPrinterDeselected(wxListEvent&);
    void OnShareChanged(wxCommandEvent&);
    void OnResetPrinterIdentity(wxCommandEvent&);
    void OnSaveSettings(wxCommandEvent&);
    void OnStartService(wxCommandEvent&);
    void OnStopService(wxCommandEvent&);
    void OnRestartService(wxCommandEvent&);
    void OnShowLogging(wxCommandEvent&);
    void OnTimer(wxTimerEvent&);

    ControlClient control_client_;
    ControlState state_;
    std::vector<PrinterInfo> printers_;
    long selected_printer_{-1};
    bool service_available_{false};
    bool mutation_pending_{false};
    AirSpoolServiceState service_state_{
        AirSpoolServiceState::unknown};
    wxTimer timer_;

    std::mutex work_mutex_;
    std::condition_variable work_condition_;
    std::deque<WorkItem> work_queue_;
    std::thread worker_;
    bool worker_stopping_{false};
    bool refresh_queued_{false};

    wxListCtrl* printer_list_;
    wxCheckBox* share_checkbox_;
    wxButton* reset_identity_button_;
    wxSpinCtrl* port_control_;
    wxChoice* log_level_control_;
    wxButton* save_settings_button_;
    wxStaticText* service_status_text_;
    wxButton* start_service_button_;
    wxButton* stop_service_button_;
    wxButton* restart_service_button_;
    wxButton* logging_button_;
    LoggingWindow* logging_window_;
};

}  // namespace airspool::gui
