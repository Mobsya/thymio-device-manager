// Windows DNS-SD entry points are optional on older Windows installations.
#pragma once
#include "discovery.h"
#include <windows.h>
#include <windns.h>

namespace mobsya {

struct windows_dns_api {
    decltype(&DnsServiceRegister) publish{};
    decltype(&DnsServiceRegisterCancel) cancel_publish{};
    decltype(&DnsServiceDeRegister) unpublish{};
    decltype(&DnsServiceConstructInstance) construct{};
    decltype(&DnsServiceFreeInstance) free_instance{};
    decltype(&DnsServiceBrowse) browse{};
    decltype(&DnsServiceBrowseCancel) cancel_browse{};
    decltype(&DnsServiceResolve) resolve{};
    decltype(&DnsServiceResolveCancel) cancel_resolve{};
    decltype(&DnsFree) free_records{};
};

std::unique_ptr<service_discovery> make_windows_discovery(boost::asio::io_context&, windows_dns_api);

} // namespace mobsya
