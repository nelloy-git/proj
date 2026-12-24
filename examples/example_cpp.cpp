#include <ebe/ebe.hpp>

#include <cstdio>

int main() {
    try {
        ebe::handle handle("example-cpp");
        handle.set_value(41);

        std::printf("name: %s\n", handle.name());
        std::printf("do_something(1) -> %d\n", handle.do_something(1));
    } catch (const ebe::error& e) {
        std::fprintf(stderr, "ebe error (%d): %s\n", static_cast<int>(e.status()), e.what());
        return 1;
    }
    return 0;
}
