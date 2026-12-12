#include <airspool/control.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace airspool {
namespace {

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw std::runtime_error("control string conversion failed");
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) throw std::runtime_error("control UTF-8 is invalid");
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), size);
    return result;
}

class Writer {
public:
    void u8(std::uint8_t value) { bytes_.push_back(value); }
    void u16(std::uint16_t value) {
        bytes_.push_back(static_cast<std::uint8_t>(value));
        bytes_.push_back(static_cast<std::uint8_t>(value >> 8U));
    }
    void u32(std::uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            bytes_.push_back(static_cast<std::uint8_t>(value >> shift));
        }
    }
    void u64(std::uint64_t value) {
        for (unsigned shift = 0; shift < 64; shift += 8) {
            bytes_.push_back(static_cast<std::uint8_t>(value >> shift));
        }
    }
    void string(const std::string& value) {
        if (value.size() > kMaximumControlPayload) {
            throw std::invalid_argument("control string is too large");
        }
        u32(static_cast<std::uint32_t>(value.size()));
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }
    void wide(const std::wstring& value) { string(wide_to_utf8(value)); }
    void raw(const std::vector<std::uint8_t>& value) {
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }
    std::vector<std::uint8_t> finish() {
        if (bytes_.size() > kMaximumControlPayload + 16ULL) {
            throw std::invalid_argument("control payload is too large");
        }
        return std::move(bytes_);
    }

private:
    std::vector<std::uint8_t> bytes_;
};

class Reader {
public:
    explicit Reader(ByteView view) : view_(view) {}
    std::size_t remaining() const { return view_.size - position_; }
    std::uint8_t u8() { require(1); return view_.data[position_++]; }
    std::uint16_t u16() {
        require(2);
        const std::uint16_t value = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(view_.data[position_]) |
            static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(view_.data[position_ + 1]) << 8U));
        position_ += 2;
        return value;
    }
    std::uint32_t u32() {
        require(4);
        std::uint32_t value = 0;
        for (unsigned shift = 0; shift < 32; shift += 8) {
            value |= static_cast<std::uint32_t>(view_.data[position_++]) << shift;
        }
        return value;
    }
    std::uint64_t u64() {
        require(8);
        std::uint64_t value = 0;
        for (unsigned shift = 0; shift < 64; shift += 8) {
            value |= static_cast<std::uint64_t>(view_.data[position_++]) << shift;
        }
        return value;
    }
    std::string string() {
        const std::uint32_t size = u32();
        require(size);
        const char* begin = reinterpret_cast<const char*>(view_.data + position_);
        std::string value(begin, begin + size);
        position_ += size;
        static_cast<void>(utf8_to_wide(value));
        return value;
    }
    std::wstring wide() { return utf8_to_wide(string()); }
    std::vector<std::uint8_t> rest() {
        std::vector<std::uint8_t> value(
            view_.data + position_, view_.data + view_.size);
        position_ = view_.size;
        return value;
    }
    void finish() {
        if (remaining() != 0) throw std::runtime_error("trailing control bytes");
    }

private:
    void require(std::size_t size) const {
        if (size > remaining()) throw std::runtime_error("truncated control payload");
    }
    ByteView view_;
    std::size_t position_{0};
};

void write_options(Writer& writer, const PrintOptions& options) {
    writer.string(options.media_keyword.value_or(""));
    writer.u8(static_cast<std::uint8_t>(options.orientation));
    writer.u32(static_cast<std::uint32_t>(options.copies));
    writer.u8(static_cast<std::uint8_t>(options.color_mode));
    writer.u8(static_cast<std::uint8_t>(options.sides));
    writer.u32(static_cast<std::uint32_t>(options.x_dpi.value_or(0)));
    writer.u32(static_cast<std::uint32_t>(options.y_dpi.value_or(0)));
}

PrintOptions read_options(Reader& reader) {
    PrintOptions options;
    const std::string media = reader.string();
    if (!media.empty()) options.media_keyword = media;
    options.orientation = static_cast<PrintOrientation>(reader.u8());
    options.copies = static_cast<std::int32_t>(reader.u32());
    options.color_mode = static_cast<PrintColorMode>(reader.u8());
    options.sides = static_cast<PrintSides>(reader.u8());
    const auto x = static_cast<std::int32_t>(reader.u32());
    const auto y = static_cast<std::int32_t>(reader.u32());
    if (x > 0 && y > 0) {
        options.x_dpi = x;
        options.y_dpi = y;
    }
    return options;
}

}  // namespace

std::vector<std::uint8_t> encode_control_frame(const ControlFrame& frame) {
    if (frame.payload.size() > kMaximumControlPayload) {
        throw std::invalid_argument("control frame payload is too large");
    }
    Writer writer;
    writer.raw({'A', 'S', 'C', 'P'});
    writer.u16(frame.version);
    writer.u16(frame.opcode);
    writer.u32(frame.request_id);
    writer.u32(static_cast<std::uint32_t>(frame.payload.size()));
    writer.raw(frame.payload);
    return writer.finish();
}

ControlFrame decode_control_frame(ByteView bytes) {
    Reader reader(bytes);
    if (reader.u8() != 'A' || reader.u8() != 'S' || reader.u8() != 'C' ||
        reader.u8() != 'P') {
        throw std::runtime_error("invalid control magic");
    }
    ControlFrame frame;
    frame.version = reader.u16();
    frame.opcode = reader.u16();
    frame.request_id = reader.u32();
    const std::uint32_t size = reader.u32();
    if (size > kMaximumControlPayload || reader.remaining() != size) {
        throw std::runtime_error("invalid control frame length");
    }
    frame.payload = reader.rest();
    return frame;
}

std::vector<std::uint8_t> encode_control_response(
    const ControlResponse& response) {
    Writer writer;
    writer.u32(response.status);
    writer.string(response.message);
    writer.raw(response.payload);
    return writer.finish();
}

ControlResponse decode_control_response(ByteView bytes) {
    Reader reader(bytes);
    ControlResponse response;
    response.status = reader.u32();
    response.message = reader.string();
    response.payload = reader.rest();
    return response;
}

std::vector<std::uint8_t> encode_control_state(const ControlState& state) {
    Writer writer;
    writer.u32(state.config.schema_version);
    writer.u16(state.config.listen_port);
    writer.u8(static_cast<std::uint8_t>(state.config.log_level));
    writer.u32(static_cast<std::uint32_t>(state.config.printers.size()));
    for (const SharedPrinterConfig& printer : state.config.printers) {
        writer.wide(printer.queue_name);
        writer.string(printer.resource_id);
        writer.string(printer.uuid);
        writer.u8(printer.enabled ? 1 : 0);
    }
    writer.u32(static_cast<std::uint32_t>(state.printers.size()));
    for (const PrinterInfo& printer : state.printers) {
        writer.wide(printer.name);
        writer.wide(printer.driver_name);
        writer.wide(printer.port_name);
        writer.u8(printer.is_default ? 1 : 0);
    }
    writer.u32(static_cast<std::uint32_t>(state.jobs.size()));
    for (const JobRecord& job : state.jobs) {
        writer.u32(job.job_id);
        writer.string(job.printer_resource);
        writer.wide(job.queue_name);
        writer.string(job.requesting_user);
        writer.string(job.document_name);
        writer.string(job.document_format);
        writer.u32(static_cast<std::uint32_t>(job.state));
        writer.u32(static_cast<std::uint32_t>(job.state_reasons.size()));
        for (const std::string& reason : job.state_reasons) writer.string(reason);
        writer.u64(job.created_unix_seconds);
        writer.u32(job.windows_job_id);
        writer.u32(static_cast<std::uint32_t>(job.impressions_completed));
        write_options(writer, job.options);
    }
    writer.string(state.discovery_error);
    return writer.finish();
}

ControlState decode_control_state(ByteView bytes) {
    Reader reader(bytes);
    ControlState state;
    state.config.schema_version = reader.u32();
    state.config.listen_port = reader.u16();
    state.config.log_level = static_cast<LogLevel>(reader.u8());
    const std::uint32_t shares = reader.u32();
    if (shares > 10000) throw std::runtime_error("too many shared printers");
    for (std::uint32_t index = 0; index < shares; ++index) {
        state.config.printers.push_back({
            reader.wide(), reader.string(), reader.string(), reader.u8() != 0});
    }
    const std::uint32_t printers = reader.u32();
    if (printers > 10000) throw std::runtime_error("too many printers");
    for (std::uint32_t index = 0; index < printers; ++index) {
        state.printers.push_back({
            reader.wide(), reader.wide(), reader.wide(), reader.u8() != 0});
    }
    const std::uint32_t jobs = reader.u32();
    if (jobs > 10000) throw std::runtime_error("too many jobs");
    for (std::uint32_t index = 0; index < jobs; ++index) {
        JobRecord job;
        job.job_id = reader.u32();
        job.printer_resource = reader.string();
        job.queue_name = reader.wide();
        job.requesting_user = reader.string();
        job.document_name = reader.string();
        job.document_format = reader.string();
        job.state = static_cast<JobState>(reader.u32());
        const std::uint32_t reasons = reader.u32();
        if (reasons > 1000) throw std::runtime_error("too many job reasons");
        for (std::uint32_t reason = 0; reason < reasons; ++reason) {
            job.state_reasons.push_back(reader.string());
        }
        job.created_unix_seconds = reader.u64();
        job.windows_job_id = reader.u32();
        job.impressions_completed = static_cast<std::int32_t>(reader.u32());
        job.options = read_options(reader);
        state.jobs.push_back(std::move(job));
    }
    state.discovery_error = reader.string();
    reader.finish();
    return state;
}

std::vector<std::uint8_t> encode_control_settings(
    const ControlSettings& settings) {
    Writer writer;
    writer.u16(settings.listen_port);
    writer.u8(static_cast<std::uint8_t>(settings.log_level));
    return writer.finish();
}

ControlSettings decode_control_settings(ByteView bytes) {
    Reader reader(bytes);
    ControlSettings settings;
    settings.listen_port = reader.u16();
    settings.log_level = static_cast<LogLevel>(reader.u8());
    reader.finish();
    if (settings.listen_port == 0 ||
        settings.log_level > LogLevel::trace) {
        throw std::runtime_error("invalid control settings");
    }
    return settings;
}

std::vector<std::uint8_t> encode_control_printer_share(
    const ControlPrinterShare& share) {
    Writer writer;
    writer.wide(share.queue_name);
    writer.u8(share.enabled ? 1 : 0);
    return writer.finish();
}

ControlPrinterShare decode_control_printer_share(ByteView bytes) {
    Reader reader(bytes);
    ControlPrinterShare share;
    share.queue_name = reader.wide();
    share.enabled = reader.u8() != 0;
    reader.finish();
    if (share.queue_name.empty()) throw std::runtime_error("empty queue name");
    return share;
}

std::vector<std::uint8_t> encode_control_printer_name(
    const std::wstring& queue_name) {
    if (queue_name.empty()) {
        throw std::invalid_argument("empty queue name");
    }
    Writer writer;
    writer.wide(queue_name);
    return writer.finish();
}

std::wstring decode_control_printer_name(ByteView bytes) {
    Reader reader(bytes);
    std::wstring queue_name = reader.wide();
    reader.finish();
    if (queue_name.empty()) {
        throw std::runtime_error("empty queue name");
    }
    return queue_name;
}

}  // namespace airspool
