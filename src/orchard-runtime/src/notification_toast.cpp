// Windows toasts for Mac notifications (notification_bridge.hpp), through C++/WinRT.
#include "orchard/notification_bridge.hpp"

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>

#include <deque>
#include <mutex>

namespace orchard::runtime {

namespace {
std::mutex g_toasts_mu;
// Clicks reach a desktop app through the toast object while it lives; keep the recent ones.
struct ShownToast {
    winrt::Windows::UI::Notifications::ToastNotification toast;
    winrt::event_token activated{};
};
std::deque<ShownToast> g_toasts;
}

void toast_thread_init() {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
        // Already initialised on this thread (in another apartment): use it as it is.
    }
}

bool toast_app_registered(const std::wstring& aumid) {
    // Windows shows a desktop app's toasts only under an AppUserModelID its Start menu knows.
    const std::wstring path = L"shell:AppsFolder\\" + aumid;
    IShellItem* item = nullptr;
    const HRESULT hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (SUCCEEDED(hr) && item) item->Release();
    return SUCCEEDED(hr);
}

bool show_app_toast(const std::wstring& aumid, const std::wstring& title, const std::wstring& subtitle,
                    const std::wstring& body, std::function<void()> on_click) {
    using namespace winrt::Windows::Data::Xml::Dom;
    using namespace winrt::Windows::UI::Notifications;
    try {
        // Fixed markup; the texts go in as text nodes, never as markup. No actions, images or
        // launch arguments: a click only reaches on_click.
        XmlDocument doc;
        doc.LoadXml(L"<toast><visual><binding template=\"ToastGeneric\"/></visual></toast>");
        auto binding = doc.GetElementsByTagName(L"binding").Item(0);
        int texts = 0;
        for (const std::wstring* s : {&title, &subtitle, &body}) {
            if (s->empty()) continue;
            auto text = doc.CreateElement(L"text");
            text.AppendChild(doc.CreateTextNode(winrt::hstring(*s)));
            binding.AppendChild(text);
            ++texts;
        }
        if (!texts) return false;
        ToastNotification toast(doc);
        winrt::event_token token{};
        if (on_click) {
            token = toast.Activated([cb = std::move(on_click)](const ToastNotification&, const winrt::Windows::Foundation::IInspectable&) {
                try { cb(); } catch (...) {}
            });
        }
        ToastNotificationManager::CreateToastNotifier(winrt::hstring(aumid)).Show(toast);
        std::lock_guard<std::mutex> lk(g_toasts_mu);
        g_toasts.push_back({toast, token});
        while (g_toasts.size() > 16) {
            try { if (g_toasts.front().activated) g_toasts.front().toast.Activated(g_toasts.front().activated); } catch (...) {}
            g_toasts.pop_front();
        }
        return true;
    } catch (...) {
        return false;
    }
}

void forget_app_toasts() {
    std::lock_guard<std::mutex> lk(g_toasts_mu);
    for (auto& t : g_toasts) {
        try { if (t.activated) t.toast.Activated(t.activated); } catch (...) {}
    }
    g_toasts.clear();
}

} // namespace orchard::runtime
