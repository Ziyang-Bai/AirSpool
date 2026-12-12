#include <airspool/config.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Rpc.h>
#include <ShlObj.h>

#include <algorithm>
#include <cctype>
#include <limits>
#include <sstream>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace airspool {
namespace {

constexpr std::uint64_t kMaximumConfigBytes = 1024ULL * 1024ULL;

[[noreturn]] void throw_windows_error(const char* operation, DWORD error) {
    throw std::system_error(
        static_cast<int>(error), std::system_category(), operation);
}

std::string trim_ascii(const std::string& value) {
    const auto is_space = [](unsigned char character) {
        return character == ' ' || character == '\t';
    };
    auto first = std::find_if_not(value.begin(), value.end(), is_space);
    auto last = std::find_if_not(value.rbegin(), value.rend(), is_space).base();
    if (first >= last) {
        return {};
    }
    return std::string(first, last);
}

std::wstring utf8_to_wide(const std::string& value, std::size_t line) {
    if (value.empty()) {
        return {};
    }
    const int required = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0);
    if (required <= 0) {
        throw ConfigError(line, "invalid UTF-8");
    }
    std::wstring converted(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8,
            MB_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            converted.data(),
            required) != required) {
        throw ConfigError(line, "invalid UTF-8");
    }
    return converted;
}

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (required <= 0) {
        throw_windows_error("WideCharToMultiByte", GetLastError());
    }
    std::string converted(static_cast<std::size_t>(required), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            value.data(),
            static_cast<int>(value.size()),
            converted.data(),
            required,
            nullptr,
            nullptr) != required) {
        throw_windows_error("WideCharToMultiByte", GetLastError());
    }
    return converted;
}

std::string unescape_value(const std::string& value, std::size_t line) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t index = 0; index < value.size(); ++index) {
        const char character = value[index];
        if (character != '\\') {
            result.push_back(character);
            continue;
        }
        if (++index == value.size()) {
            throw ConfigError(line, "unterminated escape sequence");
        }
        switch (value[index]) {
            case '\\':
                result.push_back('\\');
                break;
            case 'r':
                result.push_back('\r');
                break;
            case 'n':
                result.push_back('\n');
                break;
            default:
                throw ConfigError(line, "unsupported escape sequence");
        }
    }
    return result;
}

std::string escape_value(const std::string& value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        switch (character) {
            case '\\':
                result.append("\\\\");
                break;
            case '\r':
                result.append("\\r");
                break;
            case '\n':
                result.append("\\n");
                break;
            default:
                result.push_back(character);
                break;
        }
    }
    return result;
}

bool valid_resource_id(const std::string& value) {
    if (value.empty() || value.front() == '-' || value.back() == '-') {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](unsigned char character) {
        return std::islower(character) != 0 || std::isdigit(character) != 0 ||
               character == '-';
    });
}

bool valid_uuid(const std::string& value) {
    UUID uuid{};
    const RPC_STATUS status = UuidFromStringA(
        reinterpret_cast<RPC_CSTR>(const_cast<char*>(value.c_str())), &uuid);
    return status == RPC_S_OK;
}

std::vector<std::uint8_t> read_file(const std::wstring& path, bool& missing) {
    missing = false;
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            missing = true;
            return {};
        }
        throw_windows_error("CreateFileW(config read)", error);
    }

    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) == FALSE) {
        const DWORD error = GetLastError();
        CloseHandle(file);
        throw_windows_error("GetFileSizeEx(config)", error);
    }
    if (size.QuadPart < 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > kMaximumConfigBytes) {
        CloseHandle(file);
        throw ConfigError(0, "configuration exceeds 1 MiB");
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD copied = 0;
        const DWORD requested = static_cast<DWORD>(std::min<std::size_t>(
            bytes.size() - offset,
            static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
        if (ReadFile(file, bytes.data() + offset, requested, &copied, nullptr) ==
            FALSE) {
            const DWORD error = GetLastError();
            CloseHandle(file);
            throw_windows_error("ReadFile(config)", error);
        }
        if (copied == 0) {
            CloseHandle(file);
            throw ConfigError(0, "unexpected end of configuration file");
        }
        offset += copied;
    }
    CloseHandle(file);
    return bytes;
}

void ensure_parent_directory(const std::wstring& path) {
    const std::size_t separator = path.find_last_of(L"\\/");
    if (separator == std::wstring::npos) {
        return;
    }
    const std::wstring parent = path.substr(0, separator);
    const int result = SHCreateDirectoryExW(nullptr, parent.c_str(), nullptr);
    if (result != ERROR_SUCCESS && result != ERROR_ALREADY_EXISTS &&
        result != ERROR_FILE_EXISTS) {
        throw_windows_error("SHCreateDirectoryExW", static_cast<DWORD>(result));
    }
}

void write_atomic(const std::wstring& path, const std::string& content) {
    ensure_parent_directory(path);
    const std::wstring temporary_path = path + L".tmp";
    HANDLE file = CreateFileW(
        temporary_path.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        throw_windows_error("CreateFileW(config write)", GetLastError());
    }

    std::size_t offset = 0;
    while (offset < content.size()) {
        DWORD written = 0;
        const DWORD requested = static_cast<DWORD>(std::min<std::size_t>(
            content.size() - offset,
            static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
        if (WriteFile(
                file,
                content.data() + offset,
                requested,
                &written,
                nullptr) == FALSE ||
            written == 0) {
            const DWORD error = GetLastError();
            CloseHandle(file);
            DeleteFileW(temporary_path.c_str());
            throw_windows_error("WriteFile(config)", error);
        }
        offset += written;
    }
    if (FlushFileBuffers(file) == FALSE) {
        const DWORD error = GetLastError();
        CloseHandle(file);
        DeleteFileW(temporary_path.c_str());
        throw_windows_error("FlushFileBuffers(config)", error);
    }
    CloseHandle(file);

    if (MoveFileExW(
            temporary_path.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        const DWORD error = GetLastError();
        DeleteFileW(temporary_path.c_str());
        throw_windows_error("MoveFileExW(config)", error);
    }
}

std::uint32_t parse_unsigned(
    const std::string& value,
    std::size_t line,
    const char* name) {
    if (value.empty() || !std::all_of(value.begin(), value.end(), [](char c) {
            return c >= '0' && c <= '9';
        })) {
        throw ConfigError(line, std::string("invalid ") + name);
    }
    unsigned long parsed = 0;
    try {
        parsed = std::stoul(value);
    } catch (const std::exception&) {
        throw ConfigError(line, std::string("invalid ") + name);
    }
    if (parsed > std::numeric_limits<std::uint32_t>::max()) {
        throw ConfigError(line, std::string("invalid ") + name);
    }
    return static_cast<std::uint32_t>(parsed);
}

}  // namespace

ConfigError::ConfigError(std::size_t line, const std::string& message)
    : std::runtime_error(
          line == 0 ? message
                    : "line " + std::to_string(line) + ": " + message),
      line_(line) {}

std::size_t ConfigError::line() const noexcept {
    return line_;
}

AppConfig load_config(const std::wstring& path) {
    bool missing = false;
    const std::vector<std::uint8_t> bytes = read_file(path, missing);
    if (missing) {
        return {};
    }
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB &&
        bytes[2] == 0xBF) {
        throw ConfigError(1, "UTF-8 BOM is not supported");
    }
    const std::string content(bytes.begin(), bytes.end());
    static_cast<void>(utf8_to_wide(content, 1));

    AppConfig config;
    config.printers.clear();
    enum class Section { none, airspool, server, logging, printer };
    Section section = Section::none;
    SharedPrinterConfig* current_printer = nullptr;
    std::unordered_set<std::string> sections;
    std::unordered_set<std::string> keys;
    std::vector<std::unordered_set<std::string>> printer_keys;
    bool schema_seen = false;
    bool port_seen = false;
    bool level_seen = false;

    std::istringstream input(content);
    std::string raw_line;
    std::size_t line_number = 0;
    while (std::getline(input, raw_line)) {
        ++line_number;
        if (!raw_line.empty() && raw_line.back() == '\r') {
            raw_line.pop_back();
        }
        const std::string line = trim_ascii(raw_line);
        if (line.empty() || line.front() == ';' || line.front() == '#') {
            continue;
        }
        if (line.front() == '[') {
            if (line.size() < 3 || line.back() != ']') {
                throw ConfigError(line_number, "malformed section header");
            }
            const std::string name = line.substr(1, line.size() - 2);
            if (!sections.insert(name).second) {
                throw ConfigError(line_number, "duplicate section");
            }
            keys.clear();
            current_printer = nullptr;
            if (name == "airspool") {
                section = Section::airspool;
            } else if (name == "server") {
                section = Section::server;
            } else if (name == "logging") {
                section = Section::logging;
            } else if (name.rfind("printer:", 0) == 0) {
                const std::string resource_id = name.substr(8);
                if (!valid_resource_id(resource_id)) {
                    throw ConfigError(line_number, "invalid printer resource ID");
                }
                config.printers.push_back({});
                config.printers.back().resource_id = resource_id;
                current_printer = &config.printers.back();
                printer_keys.emplace_back();
                section = Section::printer;
            } else {
                throw ConfigError(line_number, "unknown section");
            }
            continue;
        }

        if (section == Section::none) {
            throw ConfigError(line_number, "key appears before a section");
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos || equals == 0) {
            throw ConfigError(line_number, "malformed key/value");
        }
        const std::string key = trim_ascii(line.substr(0, equals));
        const std::string value = trim_ascii(line.substr(equals + 1));
        std::unordered_set<std::string>& active_keys =
            section == Section::printer ? printer_keys.back() : keys;
        if (!active_keys.insert(key).second) {
            throw ConfigError(line_number, "duplicate key");
        }

        switch (section) {
            case Section::airspool:
                if (key != "schema_version") {
                    throw ConfigError(line_number, "unknown airspool key");
                }
                config.schema_version =
                    parse_unsigned(value, line_number, "schema version");
                if (config.schema_version != 1) {
                    throw ConfigError(line_number, "unsupported schema version");
                }
                schema_seen = true;
                break;
            case Section::server: {
                if (key != "listen_port") {
                    throw ConfigError(line_number, "unknown server key");
                }
                const std::uint32_t port =
                    parse_unsigned(value, line_number, "listen port");
                if (port == 0 || port > 65535) {
                    throw ConfigError(line_number, "listen port is out of range");
                }
                config.listen_port = static_cast<std::uint16_t>(port);
                port_seen = true;
                break;
            }
            case Section::logging:
                if (key != "level") {
                    throw ConfigError(line_number, "unknown logging key");
                }
                try {
                    config.log_level = parse_log_level(value);
                } catch (const std::invalid_argument&) {
                    throw ConfigError(line_number, "invalid log level");
                }
                level_seen = true;
                break;
            case Section::printer:
                if (key == "queue_name") {
                    current_printer->queue_name = utf8_to_wide(
                        unescape_value(value, line_number), line_number);
                    if (current_printer->queue_name.empty()) {
                        throw ConfigError(line_number, "empty printer queue name");
                    }
                } else if (key == "uuid") {
                    current_printer->uuid = value;
                    if (!valid_uuid(value)) {
                        throw ConfigError(line_number, "invalid printer UUID");
                    }
                } else if (key == "enabled") {
                    if (value == "true") {
                        current_printer->enabled = true;
                    } else if (value == "false") {
                        current_printer->enabled = false;
                    } else {
                        throw ConfigError(line_number, "invalid enabled boolean");
                    }
                } else {
                    throw ConfigError(line_number, "unknown printer key");
                }
                break;
            case Section::none:
                break;
        }
    }

    if (!schema_seen || !port_seen || !level_seen) {
        throw ConfigError(0, "configuration is missing a required section/key");
    }
    std::unordered_set<std::wstring> queue_names;
    for (std::size_t index = 0; index < config.printers.size(); ++index) {
        const SharedPrinterConfig& printer = config.printers[index];
        const auto& seen = printer_keys[index];
        if (seen.count("queue_name") == 0 || seen.count("uuid") == 0 ||
            seen.count("enabled") == 0) {
            throw ConfigError(0, "printer section is missing a required key");
        }
        if (!queue_names.insert(printer.queue_name).second) {
            throw ConfigError(0, "duplicate printer queue name");
        }
    }
    return config;
}

void save_config(const std::wstring& path, const AppConfig& config) {
    if (config.schema_version != 1 || config.listen_port == 0) {
        throw ConfigError(0, "invalid configuration values");
    }
    std::unordered_set<std::string> resource_ids;
    std::unordered_set<std::wstring> queue_names;
    std::ostringstream output;
    output << "[airspool]\r\nschema_version=1\r\n\r\n"
           << "[server]\r\nlisten_port=" << config.listen_port << "\r\n\r\n"
           << "[logging]\r\nlevel=" << log_level_name(config.log_level)
           << "\r\n";

    for (const SharedPrinterConfig& printer : config.printers) {
        if (printer.queue_name.empty() ||
            !resource_ids.insert(printer.resource_id).second ||
            !queue_names.insert(printer.queue_name).second ||
            !valid_resource_id(printer.resource_id) ||
            !valid_uuid(printer.uuid)) {
            throw ConfigError(0, "invalid or duplicate printer configuration");
        }
        output << "\r\n[printer:" << printer.resource_id << "]\r\n"
               << "queue_name="
               << escape_value(wide_to_utf8(printer.queue_name)) << "\r\n"
               << "uuid=" << printer.uuid << "\r\n"
               << "enabled=" << (printer.enabled ? "true" : "false")
               << "\r\n";
    }
    write_atomic(path, output.str());
}

std::string generate_resource_id(
    const std::wstring& queue_name,
    const AppConfig& config) {
    std::string base;
    bool previous_hyphen = true;
    for (const wchar_t character : queue_name) {
        char output = '\0';
        if (character >= L'A' && character <= L'Z') {
            output = static_cast<char>('a' + (character - L'A'));
        } else if ((character >= L'a' && character <= L'z') ||
                   (character >= L'0' && character <= L'9')) {
            output = static_cast<char>(character);
        }
        if (output != '\0') {
            base.push_back(output);
            previous_hyphen = false;
        } else if (!previous_hyphen) {
            base.push_back('-');
            previous_hyphen = true;
        }
    }
    while (!base.empty() && base.back() == '-') {
        base.pop_back();
    }
    if (base.empty()) {
        base = "printer";
    }

    const auto is_used = [&config](const std::string& candidate) {
        return std::any_of(
            config.printers.begin(),
            config.printers.end(),
            [&candidate](const SharedPrinterConfig& printer) {
                return printer.resource_id == candidate;
            });
    };
    if (!is_used(base)) {
        return base;
    }
    for (std::uint32_t suffix = 2;; ++suffix) {
        const std::string candidate = base + "-" + std::to_string(suffix);
        if (!is_used(candidate)) {
            return candidate;
        }
    }
}

std::string generate_uuid() {
    UUID uuid{};
    const RPC_STATUS create_status = UuidCreate(&uuid);
    if (create_status != RPC_S_OK && create_status != RPC_S_UUID_LOCAL_ONLY) {
        throw std::system_error(
            static_cast<int>(create_status),
            std::system_category(),
            "UuidCreate");
    }
    RPC_CSTR text = nullptr;
    const RPC_STATUS string_status = UuidToStringA(&uuid, &text);
    if (string_status != RPC_S_OK) {
        throw std::system_error(
            static_cast<int>(string_status),
            std::system_category(),
            "UuidToStringA");
    }
    std::string result(reinterpret_cast<const char*>(text));
    RpcStringFreeA(&text);
    return result;
}

}  // namespace airspool
