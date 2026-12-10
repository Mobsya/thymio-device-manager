#include "discovery.h"
#include "log.h"
#include <aware/aware.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <algorithm>
#include <optional>
#include <thread>

namespace mobsya {
namespace {

class aware_discovery final : public service_discovery {
public:
    explicit aware_discovery(boost::asio::io_context& io) : daemon(io), thread([this] { worker.run(); }) {}
    ~aware_discovery() override { stop(); }

    void publish(discovery_contact manager) override {
        boost::asio::post(worker, [this, manager = std::move(manager)] {
            try {
                publisher.emplace(worker);
                announcement.name(manager.name).endpoint(manager.endpoint).properties(manager.properties);
                announce();
            } catch (const boost::system::system_error& e) {
                mLogWarn("DNS-SD publication unavailable: {}", e.what());
            }
        });
    }

    void browse(contact_handler handler) override {
        observer = std::make_shared<contact_handler>(std::move(handler));
        boost::asio::post(worker, [this] {
            try {
                monitor.emplace(worker);
                listen();
            } catch (const boost::system::system_error& e) {
                mLogWarn("DNS-SD browse unavailable: {}", e.what());
            }
        });
    }

    void stop() override {
        worker.stop();
        if (thread.joinable()) thread.join();
        observer.reset();
        monitor.reset();
        publisher.reset();
    }

private:
    void announce() {
        // Aware can replace its input contact with the registration result.
        publication = announcement;
        publisher->async_announce(publication, [this](auto ec) {
            if (ec) mLogWarn("DNS-SD publication: {}", ec.message());
            refresh.expires_after(std::chrono::seconds(5));
            refresh.async_wait([this](auto error) { if (!error) announce(); });
        });
    }

    void listen() {
        monitor->async_listen(result, [this](auto ec) {
            if (ec) {
                mLogWarn("DNS-SD browse: {}", ec.message());
                return;
            }
            if (!result.empty()) {
                discovery_contact found{result.name(), result.type(), result.domain(),
                    static_cast<unsigned>(std::max(0, result.index())), result.endpoint(), result.properties()};
                std::weak_ptr<contact_handler> weak = observer;
                boost::asio::post(daemon, [weak, found = std::move(found)] {
                    if (auto handler = weak.lock()) (*handler)(found);
                });
            }
            // Aware consumes a pending listen for each interface in a batch.
            // Rearm inside the callback before it dispatches the next result.
            listen();
        });
    }

    boost::asio::io_context& daemon;
    boost::asio::io_context worker;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{worker.get_executor()};
    boost::asio::steady_timer refresh{worker};
    std::optional<aware::announce_socket> publisher;
    std::optional<aware::monitor_socket> monitor;
    aware::contact announcement{"mobsya"}, publication{"mobsya"}, result{"aseba"};
    std::shared_ptr<contact_handler> observer;
    std::thread thread;
};

} // namespace

std::unique_ptr<service_discovery> make_discovery(boost::asio::io_context& io) {
    return std::make_unique<aware_discovery>(io);
}
} // namespace mobsya
