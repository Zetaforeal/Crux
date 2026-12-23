#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "crux/App.hpp"

int main() {
    crux::App app("Ping");
    app.set_log_file("ping_cpp.log");

    app.command(
        "ping [--content: string=pong] [--count: int(1..1000)=1] [--interval: double(0..60)=0.0]",
        "Send pings with optional named parameters",
        [&](const crux::CommandContext& ctx) {
            const std::string& content = ctx.get_string("content");
            const std::int64_t count = ctx.get_int("count");
            const double interval_sec = ctx.get_double("interval");

            app.logger().info("ping", "start: content='" + content +
                                          "' count=" + std::to_string(count) +
                                          " interval=" + std::to_string(interval_sec) + "s");

            const auto sleep_dur = std::chrono::duration<double>(interval_sec);
            for (std::int64_t i = 0; i < count; ++i) {
                if (i > 0 && interval_sec > 0.0) {
                    std::this_thread::sleep_for(sleep_dur);
                }
                app.print("[" + std::to_string(i + 1) + "/" + std::to_string(count) + "] " + content);
            }

            app.logger().info("ping", "done");
        });

    return app.run();
}
