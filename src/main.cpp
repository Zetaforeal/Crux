#include <cstdint>
#include <limits>
#include <string>

#include "crux/App.hpp"

int main() {
    crux::App app("Crux");

    app.set_log_file("crux.log")
       .command("math add <a: int> <b: int>", "Add two integers", [&](const crux::CommandContext& ctx) {
           const auto a = ctx.get_int("a");
           const auto b = ctx.get_int("b");
           if ((b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) ||
               (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b)) {
               app.print_error("Integer overflow");
               return;
           }
           app.print(std::to_string(a) + " + " + std::to_string(b) + " = " + std::to_string(a + b));
       })
       .bind({"py", "echo"}, {"python3", "-c", "import sys; print(' '.join(sys.argv[1:]))"}, "Echo arguments via Python")
       .bind({"sys", "info"}, {"uname", "-srm"}, "Show OS and kernel info", /*allow_args=*/false);

    return app.run();
}
