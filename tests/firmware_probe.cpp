// Drives the production service against the HTTPS fixture, on the same loop as a real TDM client.
#include <aseba/thymio-device-manager/app_server.h>
#include <aseba/thymio-device-manager/aseba_endpoint.h>
#include <aseba/thymio-device-manager/fw_update_service.h>
#include <fstream>
#include <iostream>

namespace asio = boost::asio;
using namespace std::chrono_literals;
using mobsya::firmware_update_service;

int main(int argc, char** argv) {
    try {
        if(argc != 6 && argc != 7) throw std::runtime_error("expected host, port, CA file or system, scenario, port file");
        std::string scenario = argv[4];
        mobsya::firmware_server server{argv[1], argv[2]};
        if(scenario == "timeout") server.timeout = 500ms;
        asio::io_context io;
        std::unique_ptr<asio::ssl::context> tls;
        if(std::string(argv[3]) != "system") {
            tls = std::make_unique<asio::ssl::context>(asio::ssl::context::tls_client);
            tls->set_verify_mode(asio::ssl::verify_peer);
            tls->load_verify_file(argv[3]);
        }
        auto& service = asio::make_service<firmware_update_service>(io, server, std::move(tls));
        std::optional<mobsya::application_server<mobsya::tcp::socket>> app;
        if(scenario == "responsive") {
            app.emplace(io);
            app->accept();
            std::ofstream(argv[5]) << app->endpoint().port();
        }
        asio::steady_timer timer(io);
        if(scenario == "cancel") {
            timer.expires_after(250ms);
            timer.async_wait([&](auto ec) { if(!ec) service.stop(); });
        }

        firmware_update_service::image first;
        int count = 0;
        auto receive = [&](boost::system::error_code ec, firmware_update_service::image image) {
            ++count;
            if(scenario == "failure" || scenario == "node-failure" || scenario == "cancel" || scenario == "timeout" ||
               (scenario == "retry" && count <= 2)) {
                if(!ec || image) throw std::runtime_error("expected download failure");
                if(scenario == "timeout" && ec != asio::error::timed_out) throw std::runtime_error(ec.message());
                if(scenario == "cancel" && ec != asio::error::operation_aborted) throw std::runtime_error(ec.message());
            } else {
                if(ec || !image || image->empty()) throw std::runtime_error("missing firmware: " + ec.message());
                if(first && first != image) throw std::runtime_error("did not reuse the downloaded image");
                first = image;
            }
        };

#ifdef MOBSYA_TDM_ENABLE_SERIAL
        // The download was accepted on behalf of this endpoint before it disappeared.
        mobsya::aseba_endpoint::pointer endpoint;
        bool endpoint_finished = false;
        std::shared_ptr<mobsya::aseba_node> node;
        if(scenario == "unplug" || scenario == "node-failure") {
            endpoint = mobsya::aseba_endpoint::create_for_serial(io);
            endpoint->serial().set_device_info(mobsya::THYMIO2_DEVICE_ID, "fixture", argc == 7 ? argv[6] : "");
            if(argc == 7) {
                boost::system::error_code ec;
                endpoint->serial().open(ec);
                if(ec) throw std::runtime_error(ec.message());
            }
            auto callback = [&](auto ec, double, bool) {
                if(!ec || endpoint_finished) throw std::runtime_error("unexpected flash handoff");
                if(scenario == "unplug" && ec != asio::error::not_connected)
                    throw std::runtime_error("wrong disconnect error");
                endpoint_finished = true;
            };
            if(scenario == "node-failure") {
                auto description = std::make_shared<Aseba::Description>();
                description->source = 1;
                description->name = L"fixture";
                description->protocolVersion = 5;
                endpoint->handle_read({}, description);
                node = endpoint->nodes().at(0);
                if(!node->upgrade_firmware(callback) || node->get_status() != mobsya::aseba_node::status::upgrading)
                    throw std::runtime_error("failed to start node upgrade");
            } else {
                if(!endpoint->upgrade_firmware(0, callback)) throw std::runtime_error("failed to start recovery");
                asio::post(io, [endpoint] { endpoint->close(); });
            }
        }
#endif
        service.async_firmware_data(receive);
        service.async_firmware_data(receive);
        auto wait_for = [&](int n) {
            if(io.stopped()) io.restart();
            auto until = std::chrono::steady_clock::now() + 2 * server.timeout + 2s;
            while(count < n && io.run_one_until(until)) {}
            if(count != n) throw std::runtime_error("wrong number of download completions");
        };
        wait_for(2);
        if(scenario == "retry" || first) {
            service.async_firmware_data(receive);
            wait_for(3);
        }
#ifdef MOBSYA_TDM_ENABLE_SERIAL
        if(endpoint && !endpoint_finished) throw std::runtime_error("missing endpoint completion");
        if(node && node->get_status() != mobsya::aseba_node::status::available)
            throw std::runtime_error("download error left the robot unavailable");
        if(node) {
            endpoint->close();
            io.poll();
        }
#endif
        if(first) {
            io.restart();
            bool canceled = false;
            service.async_firmware_data([&](auto ec, auto data) {
                if(ec != asio::error::operation_aborted || data) throw std::runtime_error("cached handoff after stop");
                canceled = true;
            });
            service.stop();
            io.poll();
            if(!canceled) throw std::runtime_error("missing cached request completion");
        } else {
            service.stop();
        }
        return 0;
    } catch(const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
