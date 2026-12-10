#include <aseba/thymio-device-manager/discovery_windows.h>
#include <catch2/catch.hpp>
#include <cstring>
#include <vector>

namespace {
using namespace mobsya;

// The fake keeps native requests outstanding until the test explicitly
// delivers their completions, including after cancellation and destruction.
struct dns_fixture {
    static dns_fixture* current;
    boost::asio::io_context io;
    windows_dns_api api;
    DNS_SERVICE_REGISTER_REQUEST publish{}, withdrawn{};
    DNS_SERVICE_BROWSE_REQUEST browse{};
    std::vector<DNS_SERVICE_RESOLVE_REQUEST> resolutions;
    unsigned publications = 0, browse_calls = 0, withdrawals = 0, cancel_resolves = 0, cancel_publishes = 0;
    DWORD publish_status = DNS_REQUEST_PENDING;
    DNS_STATUS browse_status = DNS_REQUEST_PENDING;
    std::wstring instance_name;
    WORD port = 0;
    std::map<std::wstring, std::wstring> txt;

    dns_fixture() {
        current = this;
        api.construct = [](PCWSTR name, PCWSTR, PIP4_ADDRESS, PIP6_ADDRESS, WORD port,
                           WORD, WORD, DWORD count, PCWSTR* keys, PCWSTR* values) {
            current->instance_name = name;
            current->port = port;
            for (DWORD i = 0; i < count; ++i) current->txt[keys[i]] = values[i];
            return new DNS_SERVICE_INSTANCE{};
        };
        api.free_instance = [](PDNS_SERVICE_INSTANCE ptr) { delete ptr; };
        api.publish = [](PDNS_SERVICE_REGISTER_REQUEST req, PDNS_SERVICE_CANCEL) -> DWORD {
            ++current->publications;
            current->publish = *req;
            return current->publish_status;
        };
        api.cancel_publish = [](PDNS_SERVICE_CANCEL) -> DWORD { ++current->cancel_publishes; return 0; };
        api.unpublish = [](PDNS_SERVICE_REGISTER_REQUEST req, PDNS_SERVICE_CANCEL) -> DWORD {
            ++current->withdrawals;
            current->withdrawn = *req;
            return DNS_REQUEST_PENDING;
        };
        api.browse = [](PDNS_SERVICE_BROWSE_REQUEST req, PDNS_SERVICE_CANCEL) -> DNS_STATUS {
            ++current->browse_calls;
            current->browse = *req;
            return current->browse_status;
        };
        api.cancel_browse = [](PDNS_SERVICE_CANCEL) -> DNS_STATUS {
            current->browse.pBrowseCallback(ERROR_CANCELLED, current->browse.pQueryContext, nullptr);
            return 0;
        };
        api.resolve = [](PDNS_SERVICE_RESOLVE_REQUEST req, PDNS_SERVICE_CANCEL) -> DNS_STATUS {
            current->resolutions.push_back(*req);
            return DNS_REQUEST_PENDING;
        };
        api.cancel_resolve = [](PDNS_SERVICE_CANCEL) -> DNS_STATUS { ++current->cancel_resolves; return 0; };
        api.free_records = [](PVOID, DNS_FREE_TYPE) {};
    }

    void drain() { io.restart(); io.poll(); }

    void report(bool present) {
        wchar_t name[] = L"Dummy Node on PC._aseba._tcp.local.";
        DNS_RECORD rr{};
        rr.wType = DNS_TYPE_PTR;
        rr.dwTtl = present ? 120 : 0;
        rr.Data.PTR.pNameHost = name;
        browse.pBrowseCallback(ERROR_SUCCESS, browse.pQueryContext, &rr);
        drain();
    }

    void resolve(size_t index) {
        wchar_t key[] = L"type", value[] = L"Dummy Node";
        // The native result owns its strings until free_instance. Keep all
        // pointers valid until the posted completion has run.
        PWSTR keys[] = {key}, values[] = {value};
        IP4_ADDRESS ip = htonl(0x7f000001);
        auto instance = new DNS_SERVICE_INSTANCE{};
        instance->ip4Address = &ip;
        instance->wPort = 2020;
        instance->keys = keys;
        instance->values = values;
        instance->dwPropertyCount = 1;
        auto& req = resolutions.at(index);
        req.pResolveCompletionCallback(ERROR_SUCCESS, req.pQueryContext, instance);
        drain();
    }

    void registered() {
        publish.pRegisterCompletionCallback(ERROR_SUCCESS, publish.pQueryContext, new DNS_SERVICE_INSTANCE{});
        drain();
    }
    void deregistered() {
        REQUIRE(withdrawals == 1);
        withdrawn.pRegisterCompletionCallback(ERROR_SUCCESS, withdrawn.pQueryContext, nullptr);
    }
};

dns_fixture* dns_fixture::current{};
discovery_contact manager() {
    return {"Thymio Device Manager on PC", "mobsya", "local", 0,
            {boost::asio::ip::address_v4::any(), 8596}, {{"uuid", "test-uuid"}, {"ws-port", "8597"}}};
}

TEST_CASE_METHOD(dns_fixture, "Missing DNS-SD and independent operation failures") {
    SECTION("Missing entry points keep the event loop available") {
        auto discovery = make_windows_discovery(io, {});
        discovery->publish(manager());
        discovery->browse([](auto) { FAIL("unexpected result"); });
        bool ran = false;
        boost::asio::post(io, [&] { ran = true; });
        drain();
        REQUIRE(ran);
    }
    SECTION("A publication conflict permits browsing without repeated registration") {
        publish_status = DNS_ERROR_RECORD_ALREADY_EXISTS;
        auto discovery = make_windows_discovery(io, api);
        discovery->publish(manager());
        discovery->browse([](auto) {});
        report(true);
        REQUIRE(resolutions.size() == 1);
        resolve(0);
        io.restart();
        io.run_for(std::chrono::milliseconds(1100));
        REQUIRE(publications == 1);
    }
    SECTION("A failed browse retries without disturbing the registration") {
        browse_status = ERROR_RETRY;
        auto discovery = make_windows_discovery(io, api);
        discovery->publish(manager());
        registered();
        discovery->browse([](auto) {});
        browse_status = DNS_REQUEST_PENDING;
        io.restart();
        io.run_for(std::chrono::milliseconds(1500));
        REQUIRE(browse_calls == 2);
        REQUIRE(publications == 1);
        discovery->stop();
        deregistered();
    }
}

TEST_CASE_METHOD(dns_fixture, "DNS-SD registration content, duplicate PTRs and late completions") {
    auto discovery = make_windows_discovery(io, api);
    discovery->publish(manager());
    REQUIRE(instance_name == L"Thymio Device Manager on PC._mobsya._tcp.local");
    REQUIRE(port == 8596);
    REQUIRE(txt.at(L"uuid") == L"test-uuid");
    REQUIRE(txt.at(L"ws-port") == L"8597");
    registered();
    std::vector<discovery_contact> found;
    discovery->browse([&](auto contact) { found.push_back(std::move(contact)); });
    report(true);
    report(true);
    REQUIRE(resolutions.size() == 1);
    report(false);
    REQUIRE(cancel_resolves == 1);
    report(true);
    resolve(0);
    REQUIRE(found.empty());
    resolve(1);
    REQUIRE(found.size() == 1);
    CHECK(found.front().name == "Dummy Node on PC");
    CHECK(found.front().endpoint.port() == 2020);
    CHECK(found.front().endpoint.address().is_loopback());
    CHECK(found.front().properties.at("type") == "Dummy Node");
    report(true);
    discovery.reset();
    resolve(2);
    REQUIRE(found.size() == 1);
    deregistered();
}

TEST_CASE_METHOD(dns_fixture, "Unexpected native browse cancellation restarts the watcher") {
    auto discovery = make_windows_discovery(io, api);
    discovery->browse([](auto) {});
    browse.pBrowseCallback(ERROR_CANCELLED, browse.pQueryContext, nullptr);
    io.restart();
    io.run_for(std::chrono::milliseconds(1500));
    REQUIRE(browse_calls == 2);
}

TEST_CASE_METHOD(dns_fixture, "Resolve retries incomplete responses and preserves IPv6 interface scope") {
    auto discovery = make_windows_discovery(io, api);
    std::vector<discovery_contact> found;
    discovery->browse([&](auto contact) { found.push_back(std::move(contact)); });
    report(true);
    auto req = resolutions.at(0);
    req.pResolveCompletionCallback(ERROR_SUCCESS, req.pQueryContext, new DNS_SERVICE_INSTANCE{});
    io.restart();
    io.run_for(std::chrono::milliseconds(1500));
    REQUIRE(resolutions.size() == 2);
    req = resolutions.at(1);
    auto instance = new DNS_SERVICE_INSTANCE{};
    IP6_ADDRESS ipv6{};
    unsigned char bytes[16] = {0xfe, 0x80};
    bytes[15] = 1;
    std::memcpy(&ipv6, bytes, sizeof(bytes));
    instance->ip6Address = &ipv6;
    instance->dwInterfaceIndex = 7;
    instance->wPort = 2020;
    req.pResolveCompletionCallback(ERROR_SUCCESS, req.pQueryContext, instance);
    drain();
    REQUIRE(found.size() == 1);
    CHECK(found.front().endpoint.address().to_v6().is_link_local());
    CHECK(found.front().endpoint.address().to_v6().scope_id() == 7);
}

TEST_CASE_METHOD(dns_fixture, "Stop withdraws a successful registration before Asio dispatch") {
    auto discovery = make_windows_discovery(io, api);
    discovery->publish(manager());
    publish.pRegisterCompletionCallback(ERROR_SUCCESS, publish.pQueryContext, new DNS_SERVICE_INSTANCE{});
    discovery->stop();
    deregistered();
    drain();
}

TEST_CASE_METHOD(dns_fixture, "Registration completing successfully after stop is withdrawn") {
    auto discovery = make_windows_discovery(io, api);
    discovery->publish(manager());
    discovery.reset();
    REQUIRE(cancel_publishes == 1);
    registered();
    deregistered();
}
} // namespace
