#pragma once

#include <airspool/control.hpp>

#include <functional>
#include <memory>

namespace airspool::service {

using ControlHandler = std::function<ControlFrame(const ControlFrame&)>;

class ControlPipeServer final {
public:
    ControlPipeServer();
    ~ControlPipeServer();

    ControlPipeServer(const ControlPipeServer&) = delete;
    ControlPipeServer& operator=(const ControlPipeServer&) = delete;

    void start(ControlHandler handler);
    void stop() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace airspool::service
