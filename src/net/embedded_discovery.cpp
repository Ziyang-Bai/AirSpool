#include <airspool/discovery.hpp>

#include <airspool/logger.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

extern "C" {
#include "mDNSEmbeddedAPI.h"
#include "mDNSWin32.h"
#include "Poll.h"
#include "uDNS.h"
}

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern "C" {
extern const char ProgramName[] = "AirSpool";
mDNS mDNSStorage;
}

namespace airspool {
namespace {

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw std::runtime_error("mDNS name conversion failed");
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::string dns_label(std::string value, const std::string& fallback) {
    if (value.empty()) value = fallback;
    if (value.size() > 63) {
        value.resize(63);
        while (!value.empty() &&
               (static_cast<unsigned char>(value.back()) & 0xC0U) == 0x80U) {
            value.pop_back();
        }
    }
    return value.empty() ? fallback : value;
}

void add_txt(std::vector<std::uint8_t>& record, const std::string& entry) {
    if (entry.empty() || entry.size() > 255 ||
        record.size() + entry.size() + 1 >
            std::numeric_limits<std::uint16_t>::max()) {
        throw std::invalid_argument("mDNS TXT record is too large");
    }
    record.push_back(static_cast<std::uint8_t>(entry.size()));
    record.insert(record.end(), entry.begin(), entry.end());
}

class EmbeddedDiscoveryPublisher final : public IDiscoveryPublisher {
public:
    ~EmbeddedDiscoveryPublisher() override { stop(); }

    void publish(
        const std::vector<DiscoveryPrinter>& printers,
        std::uint16_t port) override {
        stop();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            requested_printers_ = printers;
            requested_port_ = port;
            statuses_.clear();
            ready_ = false;
            startup_error_.clear();
        }
        stopping_ = false;
        thread_ = std::thread([this]() { run(); });
        std::unique_lock<std::mutex> lock(mutex_);
        ready_condition_.wait(lock, [this]() { return ready_; });
        if (!startup_error_.empty()) {
            const std::string error = startup_error_;
            lock.unlock();
            stop();
            throw std::runtime_error(error);
        }
    }

    void stop() noexcept override {
        stopping_ = true;
        if (thread_.joinable()) thread_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        requested_printers_.clear();
        registrations_.clear();
        ready_ = false;
        startup_error_.clear();
        stopping_ = false;
    }

    std::vector<DiscoveryRegistrationStatus> status() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return statuses_;
    }

private:
    struct Registration {
        EmbeddedDiscoveryPublisher* owner{nullptr};
        std::size_t status_index{0};
        std::string base_name;
        unsigned conflict_number{1};
        domainlabel name{};
        domainname type{};
        domainname domain{};
        ServiceRecordSet service{};
        AuthRecord subtype{};
        std::unique_ptr<RData, decltype(&mDNSPlatformMemFree)> txt_storage{
            nullptr, mDNSPlatformMemFree};
    };

    static void core_callback(mDNS*, mStatus) {}

    static void CALLBACK address_changed(
        void* context, PMIB_UNICASTIPADDRESS_ROW, MIB_NOTIFICATION_TYPE) {
        static_cast<EmbeddedDiscoveryPublisher*>(context)->address_changed_ = true;
    }

    static void service_callback(
        mDNS* core,
        ServiceRecordSet* service,
        mStatus result) {
        auto* registration =
            static_cast<Registration*>(service->ServiceContext);
        EmbeddedDiscoveryPublisher& owner = *registration->owner;
        if (result == mStatus_NameConflict) {
            ++registration->conflict_number;
            const std::string renamed = dns_label(
                registration->base_name + " (" +
                    std::to_string(registration->conflict_number) + ")",
                "AirSpool");
            if (MakeDomainLabelFromLiteralString(
                    &registration->name, renamed.c_str())) {
                mDNS_RenameAndReregisterService(
                    core, service, &registration->name);
                std::lock_guard<std::mutex> lock(owner.mutex_);
                owner.statuses_[registration->status_index].registered_name =
                    renamed;
                owner.statuses_[registration->status_index].error.clear();
            }
            return;
        }
        std::lock_guard<std::mutex> lock(owner.mutex_);
        DiscoveryRegistrationStatus& status =
            owner.statuses_[registration->status_index];
        if (result == mStatus_NoError) {
            char label[MAX_ESCAPED_DOMAIN_LABEL]{};
            ConvertDomainLabelToCString_unescaped(
                &registration->name, label);
            status.registered_name = label;
            status.error.clear();
        } else if (result != mStatus_MemFree) {
            status.error = "mDNS status " + std::to_string(result);
        }
    }

    void signal_ready(const std::string& error = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        startup_error_ = error;
        ready_ = true;
        ready_condition_.notify_all();
    }

    void run() noexcept {
        bool initialized = false;
        HANDLE notification = nullptr;
        try {
            mDNSPlatformMemZero(&mDNSStorage, sizeof(mDNSStorage));
            mDNSPlatformMemZero(&platform_, sizeof(platform_));
            mDNSPlatformMemZero(cache_.data(), sizeof(cache_));
            mStatus status = mDNS_Init(
                &mDNSStorage,
                &platform_,
                cache_.data(),
                static_cast<mDNSu32>(cache_.size()),
                mDNS_Init_AdvertiseLocalAddresses,
                core_callback,
                mDNS_Init_NoInitCallbackContext);
            if (status != mStatus_NoError) {
                throw std::runtime_error(
                    "mDNS_Init failed with status " + std::to_string(status));
            }
            initialized = true;
            address_changed_ = false;
            auto watch_addresses = [&]() {
                const DWORD error = NotifyUnicastIpAddressChange(
                    AF_UNSPEC, address_changed, this, FALSE, &notification);
                if (error != NO_ERROR) {
                    notification = nullptr;
                    log(LogLevel::warning, L"discovery",
                        L"Address notification failed: " + std::to_wstring(error) +
                            L". Retrying in 30 seconds.");
                }
            };
            watch_addresses();
            status = SetupInterfaceList(&mDNSStorage);
            if (status == mStatus_NoError) {
                uDNS_SetupDNSConfig(&mDNSStorage);
            } else {
                log(LogLevel::warning, L"discovery",
                    L"Initial mDNS interface setup failed: " +
                        std::to_wstring(status) + L". Retrying.");
            }
            ULONGLONG refresh_at = platform_.interfaceCount == 0
                ? GetTickCount64() + 2000 : 0;
            ULONGLONG retry_watch_at = GetTickCount64() + 30000;

            std::vector<DiscoveryPrinter> printers;
            std::uint16_t port = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                printers = requested_printers_;
                port = requested_port_;
                statuses_.reserve(printers.size());
                registrations_.reserve(printers.size());
            }
            for (const DiscoveryPrinter& printer : printers) {
                auto registration = std::make_unique<Registration>();
                registration->owner = this;
                registration->base_name = dns_label(
                    "AirSpool - " + wide_to_utf8(printer.name),
                    "AirSpool - " + printer.resource_id);
                const auto txt = build_airprint_txt(printer, true);
                const auto txt_size = static_cast<mDNSu16>(txt.size());
                // mDNS_RegisterService expects caller-owned storage for oversized TXT records.
                if (txt_size > StandardAuthRDSize) {
                    registration->txt_storage.reset(static_cast<RData*>(
                        mDNSPlatformMemAllocateClear(
                            static_cast<mDNSu32>(sizeofRDataHeader + txt_size))));
                    if (!registration->txt_storage) throw std::bad_alloc();
                    registration->txt_storage->MaxRDLength = txt_size;
                }
                if (!MakeDomainLabelFromLiteralString(
                        &registration->name,
                        registration->base_name.c_str()) ||
                    !MakeDomainNameFromDNSNameString(
                        &registration->type, "_ipp._tcp.") ||
                    !MakeDomainNameFromDNSNameString(
                        &registration->domain, "local.")) {
                    throw std::runtime_error("invalid mDNS service name");
                }
                mDNS_SetupResourceRecord(
                    &registration->subtype,
                    nullptr,
                    mDNSInterface_Any,
                    kDNSQType_ANY,
                    kStandardTTL,
                    0,
                    AuthRecordAny,
                    nullptr,
                    nullptr);
                if (!MakeDomainNameFromDNSNameString(
                        &registration->subtype.namestorage,
                        "_universal")) {
                    throw std::runtime_error("invalid mDNS subtype");
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    registration->status_index = statuses_.size();
                    statuses_.push_back({
                        printer.resource_id,
                        registration->base_name,
                        {}});
                }
                status = mDNS_RegisterService(
                    &mDNSStorage,
                    &registration->service,
                    &registration->name,
                    &registration->type,
                    &registration->domain,
                    nullptr,
                    mDNSOpaque16fromIntVal(port),
                    registration->txt_storage.get(),
                    txt.data(),
                    txt_size,
                    &registration->subtype,
                    1,
                    mDNSInterface_Any,
                    service_callback,
                    registration.get(),
                    0);
                if (status != mStatus_NoError) {
                    throw std::runtime_error(
                        "mDNS_RegisterService failed with status " +
                        std::to_string(status));
                }
                registrations_.push_back(std::move(registration));
            }
            signal_ready();

            while (!stopping_) {
                const ULONGLONG now = GetTickCount64();
                if (!notification && now >= retry_watch_at) {
                    watch_addresses();
                    retry_watch_at = now + 30000;
                    refresh_at = now;
                }
                // Windows may notify before GetAdaptersAddresses has caught up.
                if (address_changed_.exchange(false)) {
                    refresh_at = now + 2000;
                }
                if (refresh_at && now >= refresh_at) {
                    InterfaceListDidChange(&mDNSStorage);
                    // The Windows responder retires old interfaces via APCs.
                    while (SleepEx(0, TRUE) == WAIT_IO_COMPLETION) {}
                    if (platform_.interfaceCount == 0) {
                        log(LogLevel::warning, L"discovery",
                            L"No mDNS interfaces available. Retrying in 30 seconds.");
                        refresh_at = now + 30000;
                    } else {
                        log(LogLevel::info, L"discovery",
                            L"Refreshed mDNS network interfaces.");
                        refresh_at = 0;
                    }
                }
                // The Windows core uses a wrapping 32-bit millisecond clock.
                const mDNSu32 next = mDNS_Execute(&mDNSStorage);
                const mDNSu32 current = mDNS_TimeNow(&mDNSStorage);
                const auto interval = static_cast<mDNSs32>(next - current);
                mDNSPoll(static_cast<DWORD>(std::clamp<mDNSs32>(interval, 1, 250)));
            }
            for (const auto& registration : registrations_) {
                mDNS_DeregisterService(&mDNSStorage, &registration->service);
            }
            for (int iteration = 0; iteration < 3; ++iteration) {
                mDNS_Execute(&mDNSStorage);
                mDNSPoll(20);
            }
        } catch (const std::exception& error) {
            signal_ready(error.what());
        }
        if (notification) CancelMibChangeNotify2(notification);
        if (initialized) {
            mDNS_Close(&mDNSStorage);
            PollCleanup();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable ready_condition_;
    std::vector<DiscoveryPrinter> requested_printers_;
    std::uint16_t requested_port_{0};
    std::vector<DiscoveryRegistrationStatus> statuses_;
    std::vector<std::unique_ptr<Registration>> registrations_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> address_changed_{false};
    bool ready_{false};
    std::string startup_error_;
    mDNS_PlatformSupport platform_{};
    std::array<CacheEntity, 500> cache_{};
};

}  // namespace

const std::vector<std::string>& airprint_document_formats() {
    static const std::vector<std::string> formats{
        "application/pdf",
        "image/jpeg",
        "image/png",
        "image/urf"};
    return formats;
}

std::vector<std::string> airprint_urf_supported(
    const PrinterCapabilities& capabilities) {
    std::vector<std::string> tokens{"W8"};
    if (capabilities.supports_color) {
        tokens.push_back("SRGB24");
    }
    tokens.push_back("CP1");
    if (capabilities.supports_duplex) {
        tokens.push_back("DM1");
    }
    tokens.push_back("RS300");
    return tokens;
}

std::vector<std::uint8_t> build_airprint_txt(
    const DiscoveryPrinter& printer,
    bool include_urf) {
    std::vector<std::uint8_t> record;
    add_txt(record, "txtvers=1");
    add_txt(record, "qtotal=1");
    add_txt(record, "rp=printers/" + printer.resource_id);
    add_txt(record, "ty=" + wide_to_utf8(printer.driver_name));
    add_txt(record, "product=(" + wide_to_utf8(printer.driver_name) + ")");
    std::string pdl = "pdl=";
    bool first_format = true;
    for (const std::string& format : airprint_document_formats()) {
        if (!include_urf && format == "image/urf") {
            continue;
        }
        if (!first_format) {
            pdl.push_back(',');
        }
        first_format = false;
        pdl.append(format);
    }
    add_txt(record, pdl);
    add_txt(
        record,
        std::string("Color=") +
            (printer.capabilities.supports_color ? "T" : "F"));
    add_txt(
        record,
        std::string("Duplex=") +
            (printer.capabilities.supports_duplex ? "T" : "F"));
    add_txt(record, "Copies=T");
    add_txt(record, "UUID=" + printer.uuid);
    if (include_urf) {
        std::string urf = "URF=";
        bool first_token = true;
        for (const std::string& token :
             airprint_urf_supported(printer.capabilities)) {
            if (!first_token) {
                urf.push_back(',');
            }
            first_token = false;
            urf.append(token);
        }
        add_txt(record, urf);
    }
    return record;
}

std::unique_ptr<IDiscoveryPublisher> make_embedded_discovery_publisher() {
    return std::make_unique<EmbeddedDiscoveryPublisher>();
}

}  // namespace airspool
