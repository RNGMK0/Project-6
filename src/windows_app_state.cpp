#include "project6/windows_app_state.hpp"

#include <bit>

namespace project6::windows_host {

AppStateSubscription::AppStateSubscription(PAPPSTATE_CHANGE_ROUTINE callback, void* context) noexcept {
    if (!callback) return;
    module_ = LoadLibraryExW(L"api-ms-win-core-psm-appnotify-l1-1-0.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module_) {
        status_ = GetLastError();
        return;
    }
    const auto register_address = GetProcAddress(module_, "RegisterAppStateChangeNotification");
    const auto unregister_address = GetProcAddress(module_, "UnregisterAppStateChangeNotification");
    if (!register_address || !unregister_address) {
        status_ = ERROR_PROC_NOT_FOUND;
        return;
    }
    unregister_ = std::bit_cast<decltype(unregister_)>(unregister_address);
    const auto register_callback = std::bit_cast<decltype(&RegisterAppStateChangeNotification)>(register_address);
    status_ = register_callback(callback, context, &registration_);
    if (status_ != ERROR_SUCCESS) registration_ = nullptr;
    else if (!registration_) status_ = ERROR_INVALID_HANDLE;
}

AppStateSubscription::~AppStateSubscription() {
    if (registration_) unregister_(registration_);
    if (module_) FreeLibrary(module_);
}

} // namespace project6::windows_host
