#pragma once

#include <windows.h>
#include <appnotify.h>

namespace project6::windows_host {

// The callback and its context must remain valid until the subscription is destroyed.
class AppStateSubscription {
public:
    AppStateSubscription(PAPPSTATE_CHANGE_ROUTINE callback, void* context) noexcept;
    ~AppStateSubscription();
    AppStateSubscription(const AppStateSubscription&) = delete;
    AppStateSubscription& operator=(const AppStateSubscription&) = delete;

    [[nodiscard]] ULONG status() const noexcept { return status_; }

private:
    HMODULE module_ = nullptr;
    PAPPSTATE_REGISTRATION registration_ = nullptr;
    decltype(&UnregisterAppStateChangeNotification) unregister_ = nullptr;
    ULONG status_ = ERROR_INVALID_PARAMETER;
};

} // namespace project6::windows_host
