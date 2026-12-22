#include "crux/App.hpp"

int main() {
    crux::App app("Crux");

    app.set_log_file("crux.log")
       .load_manifest("crux.conf")
       .bind({"py", "echo"}, {"python3", "-c", "import sys; print(' '.join(sys.argv[1:]))"}, "Echo arguments via Python")
       .bind({"sys", "info"}, {"uname", "-srm"}, "Show OS and kernel info");

    return app.run();
}
