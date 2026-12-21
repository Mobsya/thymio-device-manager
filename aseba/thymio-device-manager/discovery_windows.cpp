#include "discovery_windows.h"
#include "log.h"
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <algorithm>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

namespace mobsya {
namespace {
namespace asio = boost::asio;

windows_dns_api load_api() {
    // Keep the system DLL loaded for late completion callbacks at process shutdown.
    static HMODULE module = LoadLibraryExW(L"dnsapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    windows_dns_api api;
    if (!module) return api;
#define DNS_ENTRY(field, symbol) api.field = reinterpret_cast<decltype(api.field)>(GetProcAddress(module, #symbol))
    DNS_ENTRY(publish, DnsServiceRegister);
    DNS_ENTRY(cancel_publish, DnsServiceRegisterCancel);
    DNS_ENTRY(unpublish, DnsServiceDeRegister);
    DNS_ENTRY(construct, DnsServiceConstructInstance);
    DNS_ENTRY(free_instance, DnsServiceFreeInstance);
    DNS_ENTRY(browse, DnsServiceBrowse);
    DNS_ENTRY(cancel_browse, DnsServiceBrowseCancel);
    DNS_ENTRY(resolve, DnsServiceResolve);
    DNS_ENTRY(cancel_resolve, DnsServiceResolveCancel);
    DNS_ENTRY(free_records, DnsFree);
#undef DNS_ENTRY
    return api;
}

std::wstring wide(const std::string& s) {
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    std::wstring result(length, L'\0');
    if (length) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), result.data(), length);
    return result;
}

std::string utf8(const std::wstring& s) {
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string result(length, '\0');
    if (length) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), int(s.size()), result.data(), length, nullptr, nullptr);
    return result;
}

constexpr wchar_t query[] = L"_aseba._tcp.local";
struct dns_name_less {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

std::wstring aseba_name(std::wstring fqdn) {
    if (!fqdn.empty() && fqdn.back() == L'.') fqdn.pop_back();
    static const std::wstring suffix = std::wstring(L".") + query;
    if (fqdn.size() <= suffix.size()) return {};
    const size_t end = fqdn.size() - suffix.size();
    if (CompareStringOrdinal(fqdn.c_str() + end, -1, suffix.c_str(), -1, TRUE) != CSTR_EQUAL) return {};
    return fqdn.substr(0, end);
}

// Native callbacks can outlive stop(). Serialize posting against detachment of
// the io_context and suppress handlers already queued when stop() was called.
struct callback_queue {
    explicit callback_queue(asio::io_context& ctx) : io(&ctx) {}
    void post(std::function<void()> f) {
        std::lock_guard<std::mutex> lock(mutex);
        if (io) asio::post(*io, [weak = std::weak_ptr<int>(lifetime), f = std::move(f)] {
            if (weak.lock()) f();
        });
    }
    std::weak_ptr<int> token() const { return lifetime; } // Only called on the daemon executor.
    void detach() {
        std::lock_guard<std::mutex> lock(mutex);
        io = nullptr;
        lifetime.reset();
    }
    std::mutex mutex;
    asio::io_context* io;
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
};

// Each asynchronous invocation retains its request and cancellation handle
// until the native completion, including after withdrawal or daemon shutdown.
template<class Request>
struct operation : std::enable_shared_from_this<operation<Request>> {
    Request request{};
    DNS_SERVICE_CANCEL cancel{};
    std::wstring name;
    windows_dns_api api;
    std::shared_ptr<operation> pending;
    std::function<void(DWORD, std::shared_ptr<DNS_SERVICE_INSTANCE>)> completed;
    std::function<void(DWORD, std::vector<std::pair<std::wstring, bool>>)> browsed;
    // Keep the input service alive through both registration and deregistration.
    std::shared_ptr<DNS_SERVICE_INSTANCE> service;
};

using registration = operation<DNS_SERVICE_REGISTER_REQUEST>;
using browse_operation = operation<DNS_SERVICE_BROWSE_REQUEST>;
using resolution = operation<DNS_SERVICE_RESOLVE_REQUEST>;

template<class Op>
void WINAPI instance_complete(DWORD status, void* context, DNS_SERVICE_INSTANCE* instance) {
    auto op = static_cast<Op*>(context)->shared_from_this();
    op->pending.reset();
    auto result = op->service;
    if (instance != result.get()) {
        result = std::shared_ptr<DNS_SERVICE_INSTANCE>(instance, [api = op->api](auto p) {
            if (p) api.free_instance(p);
        });
    }
    // The registration completion also handles a successful registration that
    // raced with stop(), independently of the daemon's event loop.
    op->completed(status, std::move(result));
}

void WINAPI browse_complete(DWORD status, void* context, PDNS_RECORD records) {
    auto op = static_cast<browse_operation*>(context)->shared_from_this();
    std::vector<std::pair<std::wstring, bool>> updates;
    for (auto rr = records; rr; rr = rr->pNext) {
        if (rr->wType != DNS_TYPE_PTR || !rr->Data.PTR.pNameHost) continue;
        std::wstring name(rr->Data.PTR.pNameHost);
        if (!name.empty() && name.back() == L'.') name.pop_back();
        if (!aseba_name(name).empty()) updates.emplace_back(std::move(name), rr->dwTtl != 0 && !rr->Flags.S.Delete);
    }
    if (records) op->api.free_records(records, DnsFreeRecordList);
    if (status == ERROR_CANCELLED) op->pending.reset();
    op->browsed(status, std::move(updates));
}

struct resolve_job {
    explicit resolve_job(asio::any_io_executor executor) : retry(executor) {}
    asio::steady_timer retry;
    unsigned attempts = 0;
    std::shared_ptr<resolution> active;
};

// A successful registration owns a lease. Its last owner may be the callback
// thread when shutdown races with completion; withdrawal works on either thread.
struct registered_service {
    windows_dns_api api;
    std::shared_ptr<DNS_SERVICE_INSTANCE> instance;
    ~registered_service() {
        auto op = std::make_shared<registration>();
        op->api = api;
        op->service = std::move(instance);
        op->request.Version = DNS_QUERY_REQUEST_VERSION1;
        op->request.pServiceInstance = op->service.get();
        op->request.pQueryContext = op.get();
        op->request.pRegisterCompletionCallback = instance_complete<registration>;
        op->completed = [](auto, auto) {};
        op->pending = op;
        if (api.unpublish(&op->request, nullptr) != DNS_REQUEST_PENDING) op->pending.reset();
    }
};

// Publish completion and stop may run on different threads. Transfer the
// registration here before posting status so stop can withdraw it immediately.
struct publication_lifetime {
    void acquired(std::shared_ptr<registered_service> value) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!stopped) service = std::move(value);
    }
    void stop() {
        std::shared_ptr<registered_service> release;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopped = true;
            release = std::move(service);
        }
    }
    std::mutex mutex;
    bool stopped = false;
    std::shared_ptr<registered_service> service;
};

class windows_discovery final : public service_discovery {
public:
    windows_discovery(asio::io_context& io, windows_dns_api functions)
        : api(functions), queue(std::make_shared<callback_queue>(io)), pub_retry(io), browse_retry(io) {}
    ~windows_discovery() override { stop(); }

    void publish(discovery_contact manager) override {
        if (!api.publish || !api.unpublish || !api.cancel_publish || !api.construct || !api.free_instance) {
            unavailable();
            return;
        }
        advertisement = std::move(manager);
        start_publish();
    }
    void browse(contact_handler handler) override {
        if (!api.browse || !api.cancel_browse || !api.resolve || !api.cancel_resolve || !api.free_records || !api.free_instance) {
            unavailable();
            return;
        }
        on_contact = std::move(handler);
        start_browse();
    }
    void stop() override {
        queue->detach();
        pub_retry.cancel();
        browse_retry.cancel();
        if (publishing) api.cancel_publish(&publishing->cancel);
        publishing.reset();
        publication->stop();
        stop_browse();
    }

private:
    void unavailable() {
        if (!warned) mLogWarn("Native DNS-SD functions unavailable; discovery is limited. Direct connections remain available.");
        warned = true;
    }
    void retry(asio::steady_timer& timer, unsigned seconds, std::function<void()> action) {
        timer.expires_after(std::chrono::seconds(seconds));
        timer.async_wait([weak = queue->token(), action = std::move(action)](auto error) {
            if (!error && weak.lock()) action();
        });
    }
    template<class Op>
    std::shared_ptr<Op> prepare() {
        auto op = std::make_shared<Op>();
        op->api = api;
        op->request.Version = DNS_QUERY_REQUEST_VERSION1;
        op->request.pQueryContext = op.get();
        return op;
    }
    void publish_error(DWORD status) {
        mLogWarn("DNS-SD publication failed (Windows error {})", status);
        if (status == DNS_ERROR_RCODE_YXDOMAIN || status == DNS_ERROR_RCODE_YXRRSET ||
            status == DNS_ERROR_RECORD_ALREADY_EXISTS || status == ERROR_DUP_NAME) return;
        retry(pub_retry, publish_delay, [this] { start_publish(); });
        publish_delay = (std::min)(publish_delay * 2, 30u);
    }
    void start_publish() {
        auto op = prepare<registration>();
        const auto name = wide(advertisement.name) + L"._mobsya._tcp.local";
        wchar_t host[MAX_COMPUTERNAME_LENGTH + 256]{};
        DWORD size = static_cast<DWORD>(std::size(host));
        if (!GetComputerNameExW(ComputerNameDnsHostname, host, &size)) {
            publish_error(GetLastError());
            return;
        }
        const auto hostname = std::wstring(host) + L".local";
        const auto uuid = wide(advertisement.properties.at("uuid"));
        const auto ws_port = wide(advertisement.properties.at("ws-port"));
        PCWSTR keys[] = {L"uuid", L"ws-port"};
        PCWSTR values[] = {uuid.c_str(), ws_port.c_str()};
        auto instance = api.construct(name.c_str(), hostname.c_str(), nullptr, nullptr,
                                      advertisement.endpoint.port(), 0, 0, 2, keys, values);
        if (!instance) {
            publish_error(ERROR_NOT_ENOUGH_MEMORY);
            return;
        }
        op->service = {instance, api.free_instance};
        op->request.pServiceInstance = instance;
        op->request.pRegisterCompletionCallback = instance_complete<registration>;
        op->completed = [this, q = queue, owner = publication, functions = api, original = op->service](DWORD status, auto result) {
            std::shared_ptr<registered_service> acquired;
            if (status == ERROR_SUCCESS) {
                acquired = std::make_shared<registered_service>();
                acquired->api = functions;
                acquired->instance = result ? result : original;
                owner->acquired(std::move(acquired));
            }
            q->post([this, status] {
                publishing.reset();
                if (status != ERROR_SUCCESS) publish_error(status);
            });
        };
        publishing = op;
        op->pending = op;
        DWORD status = api.publish(&op->request, &op->cancel);
        if (status != DNS_REQUEST_PENDING) {
            op->pending.reset();
            publishing.reset();
            publish_error(status);
        }
    }
    void stop_browse() {
        if (watch) api.cancel_browse(&watch->cancel);
        watch.reset();
        for (auto& item : resolving) cancel_job(*item.second);
        resolving.clear();
    }
    void browse_error(DWORD status) {
        stop_browse();
        mLogWarn("DNS-SD browse failed (Windows error {})", status);
        retry(browse_retry, browse_delay, [this] { start_browse(); });
        browse_delay = (std::min)(browse_delay * 2, 30u);
    }
    void start_browse() {
        auto op = prepare<browse_operation>();
        op->request.QueryName = query;
        op->request.pBrowseCallback = browse_complete;
        op->browsed = [this, q = queue, weak = std::weak_ptr<browse_operation>(op)](DWORD status, auto updates) {
            q->post([this, weak, status, updates = std::move(updates)] {
                if (!watch || watch != weak.lock()) return;
                if (status != ERROR_SUCCESS) {
                    if (status == ERROR_CANCELLED) watch.reset();
                    browse_error(status);
                    return;
                }
                browse_delay = 1;
                for (const auto& update : updates) sighting(update.first, update.second);
            });
        };
        watch = op;
        op->pending = op;
        DWORD status = api.browse(&op->request, &op->cancel);
        if (status != DNS_REQUEST_PENDING) {
            op->pending.reset();
            watch.reset();
            browse_error(status);
        }
    }
    void cancel_job(resolve_job& job) {
        job.retry.cancel();
        if (job.active) api.cancel_resolve(&job.active->cancel);
    }
    void sighting(const std::wstring& name, bool present) {
        auto it = resolving.find(name);
        if (it != resolving.end()) {
            if (!present) {
                cancel_job(*it->second);
                resolving.erase(it);
            }
            return;
        }
        if (present) {
            auto job = std::make_shared<resolve_job>(browse_retry.get_executor());
            resolving.emplace(name, job);
            resolve(name, *job);
        }
    }
    void resolve(const std::wstring& name, resolve_job& job) {
        ++job.attempts;
        auto op = prepare<resolution>();
        op->name = name;
        op->request.QueryName = op->name.data();
        op->request.pResolveCompletionCallback = instance_complete<resolution>;
        op->completed = [this, q = queue, name, weak = std::weak_ptr<resolution>(op)](DWORD status, auto result) {
            q->post([this, name, weak, status, result] {
                auto it = resolving.find(name);
                if (it == resolving.end() || it->second->active != weak.lock()) return;
                it->second->active.reset();
                if (status == ERROR_SUCCESS && result && resolved(name, *result)) resolving.erase(it);
                else retry_resolve(it, status);
            });
        };
        job.active = op;
        op->pending = op;
        auto status = api.resolve(&op->request, &op->cancel);
        if (status != DNS_REQUEST_PENDING) {
            op->pending.reset();
            job.active.reset();
            retry_resolve(resolving.find(name), status);
        }
    }
    using jobs = std::map<std::wstring, std::shared_ptr<resolve_job>, dns_name_less>;
    void retry_resolve(jobs::iterator it, DWORD status) {
        auto& job = *it->second;
        // SRV/TXT and address records can arrive separately. Limit retries
        // when an advertiser vanishes without sending a goodbye.
        if (job.attempts == 3) {
            mLogWarn("DNS-SD could not resolve {} (Windows status {})", utf8(it->first), status);
            resolving.erase(it);
            return;
        }
        retry(job.retry, job.attempts, [this, name = it->first, weak = std::weak_ptr<resolve_job>(it->second)] {
            if (auto current = weak.lock()) resolve(name, *current);
        });
    }
    bool resolved(const std::wstring& name, const DNS_SERVICE_INSTANCE& instance) {
        asio::ip::address address;
        if (instance.ip4Address) {
            asio::ip::address_v4::bytes_type bytes;
            std::memcpy(bytes.data(), instance.ip4Address, bytes.size());
            address = asio::ip::address_v4(bytes);
        } else if (instance.ip6Address) {
            asio::ip::address_v6::bytes_type bytes;
            std::memcpy(bytes.data(), instance.ip6Address, bytes.size());
            asio::ip::address_v6 ipv6(bytes);
            if (ipv6.is_link_local()) ipv6.scope_id(instance.dwInterfaceIndex);
            address = ipv6;
        }
        if (address.is_unspecified() || !instance.wPort) return false;
        discovery_contact contact{utf8(aseba_name(name)), "aseba", "local", instance.dwInterfaceIndex,
                                  {address, instance.wPort}, {}};
        for (DWORD i = 0; i < instance.dwPropertyCount; ++i) {
            if (instance.keys && instance.keys[i] && instance.values && instance.values[i])
                contact.properties.emplace(utf8(instance.keys[i]), utf8(instance.values[i]));
        }
        on_contact(std::move(contact));
        return true;
    }

    windows_dns_api api;
    std::shared_ptr<callback_queue> queue;
    asio::steady_timer pub_retry, browse_retry;
    unsigned publish_delay = 1, browse_delay = 1;
    bool warned = false;
    discovery_contact advertisement;
    contact_handler on_contact;
    std::shared_ptr<registration> publishing;
    std::shared_ptr<publication_lifetime> publication = std::make_shared<publication_lifetime>();
    std::shared_ptr<browse_operation> watch;
    jobs resolving;
};
} // namespace

std::unique_ptr<service_discovery> make_windows_discovery(asio::io_context& io, windows_dns_api api) {
    return std::make_unique<windows_discovery>(io, api);
}

std::unique_ptr<service_discovery> make_discovery(asio::io_context& io) {
    return make_windows_discovery(io, load_api());
}
} // namespace mobsya
