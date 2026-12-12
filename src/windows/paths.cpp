#include <airspool/config.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <ShlObj.h>

#include <system_error>

namespace airspool {

std::wstring default_data_root() {
    wchar_t common_app_data[MAX_PATH]{};
    const HRESULT result = SHGetFolderPathW(
        nullptr,
        CSIDL_COMMON_APPDATA | CSIDL_FLAG_CREATE,
        nullptr,
        SHGFP_TYPE_CURRENT,
        common_app_data);
    if (FAILED(result)) {
        throw std::system_error(
            static_cast<int>(result),
            std::system_category(),
            "SHGetFolderPathW(CSIDL_COMMON_APPDATA)");
    }

    std::wstring path(common_app_data);
    if (!path.empty() && path.back() != L'\\') {
        path.push_back(L'\\');
    }
    path.append(L"AirSpool");
    return path;
}

}  // namespace airspool
