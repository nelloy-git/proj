#include "ebe_c_api.h"
#include "ebe_extension.h"

#include "Done_bfbs_generated.h"
#include "Done_generated.h"
#include "Ping_bfbs_generated.h"
#include "Ping_generated.h"
#include "Pong_bfbs_generated.h"
#include "Pong_generated.h"

#include <flatbuffers/flatbuffers.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <dlfcn.h>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// Builds the schema description for a generated type.
ebe_schema_info schemaInfo(const char* name, const uint8_t* binarySchema, std::uint64_t binarySchemaSize) {
    ebe_schema_info info{};
    info.name               = name;
    info.binary_schema      = binarySchema;
    info.binary_schema_size = binarySchemaSize;
    return info;
}

struct LoadedExtension {
    void*       handle{nullptr};
    std::string path;
};

class ExtensionLoader {
public:
    ExtensionLoader() = default;

    ~ExtensionLoader() {
        for (auto& extension : extensions_) {
            if (extension.handle != nullptr) {
                dlclose(extension.handle);
            }
        }
    }

    ExtensionLoader(const ExtensionLoader&)            = delete;
    ExtensionLoader& operator=(const ExtensionLoader&) = delete;

    bool load(const char* path, ebe_bus* bus) {
        void* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr) {
            std::cerr << "dlopen(" << path << ") failed: " << dlerror() << '\n';
            return false;
        }

        const auto init = reinterpret_cast<ebe_extension_init_fn>(dlsym(handle, EBE_EXTENSION_INIT_SYMBOL));
        if (init == nullptr) {
            std::cerr << "dlsym(" << path << ", " << EBE_EXTENSION_INIT_SYMBOL << ") failed: " << dlerror() << '\n';
            dlclose(handle);
            return false;
        }

        const auto status = init(bus);
        if (status != EBE_STATUS_OK) {
            std::cerr << "extension " << path << " init failed: " << status << '\n';
            dlclose(handle);
            return false;
        }

        extensions_.push_back(LoadedExtension{handle, path});
        return true;
    }

private:
    std::vector<LoadedExtension> extensions_;
};

struct DoneFlag {
    std::atomic<bool> done{false};
};

ebe_result EBE_CALL onDone(void* user, ebe_event_id event, ebe_buffer payload) {
    static_cast<void>(event);
    static_cast<void>(payload);

    auto* flag = static_cast<DoneFlag*>(user);
    flag->done.store(true, std::memory_order_release);
    return EBE_RESULT_COMPLETE;
}

}  // namespace

int main() {
    ebe_bus* bus = ebe_bus_create();
    if (bus == nullptr) {
        std::cerr << "ebe_bus_create failed\n";
        return 1;
    }

    // The host registers the documented events. Extensions resolve these events by name (see the extension
    // sources), so no context is passed to ebe_extension_init().
    ebe_schema_id pingSchema = 0;
    ebe_schema_id pongSchema = 0;
    ebe_schema_id doneSchema = 0;
    const auto    pingInfo   = schemaInfo("Ping",
                                          ebe::demo::PingBinarySchema::data(),
                                          ebe::demo::PingBinarySchema::size());
    const auto    pongInfo   = schemaInfo("Pong",
                                          ebe::demo::PongBinarySchema::data(),
                                          ebe::demo::PongBinarySchema::size());
    const auto    doneInfo   = schemaInfo("Done",
                                          ebe::demo::DoneBinarySchema::data(),
                                          ebe::demo::DoneBinarySchema::size());
    if (ebe_register_schema(bus, &pingInfo, &pingSchema) != EBE_STATUS_OK
        or ebe_register_schema(bus, &pongInfo, &pongSchema) != EBE_STATUS_OK
        or ebe_register_schema(bus, &doneInfo, &doneSchema) != EBE_STATUS_OK) {
        std::cerr << "schema registration failed\n";
        ebe_bus_destroy(bus);
        return 1;
    }

    ebe_event_id pingEvent = 0;
    ebe_event_id pongEvent = 0;
    ebe_event_id doneEvent = 0;
    if (ebe_register_event(bus, "Ping", pingSchema, &pingEvent) != EBE_STATUS_OK
        or ebe_register_event(bus, "Pong", pongSchema, &pongEvent) != EBE_STATUS_OK
        or ebe_register_event(bus, "Done", doneSchema, &doneEvent) != EBE_STATUS_OK) {
        std::cerr << "event registration failed\n";
        ebe_bus_destroy(bus);
        return 1;
    }

    DoneFlag          doneFlag;
    ebe_subscriber_id doneSubscriber = 0;
    if (ebe_register_subscriber(bus, &onDone, &doneFlag, &doneSubscriber) != EBE_STATUS_OK
        or ebe_subscribe(bus, doneEvent, doneSubscriber) != EBE_STATUS_OK) {
        std::cerr << "done subscriber registration failed\n";
        ebe_bus_destroy(bus);
        return 1;
    }

    ExtensionLoader loader;
    if (not loader.load(PING_EXTENSION_PATH, bus)
        or not loader.load(PONG_EXTENSION_PATH, bus)
        or not loader.load(LOGGER_EXTENSION_PATH, bus)) {
        ebe_bus_destroy(bus);
        return 1;
    }

    flatbuffers::FlatBufferBuilder builder;
    ebe::demo::FinishPingBuffer(builder, ebe::demo::CreatePing(builder, 0));
    const auto buffer = builder.Release();

    // Publish through a message handle: the bus retains it for every queue entry, so the demo can drop its own
    // reference immediately and the bytes stay alive until the last subscriber has run.
    ebe_message* message = nullptr;
    if (ebe_message_create(bus, buffer.data(), static_cast<std::uint64_t>(buffer.size()), &message) != EBE_STATUS_OK) {
        std::cerr << "message creation failed\n";
        ebe_bus_destroy(bus);
        return 1;
    }

    ebe_dispatch_report published{};
    const auto          publishStatus = ebe_publish_message(bus, pingEvent, message, &published);
    ebe_message_release(message);
    if (publishStatus != EBE_STATUS_OK) {
        std::cerr << "initial publish failed\n";
        ebe_bus_destroy(bus);
        return 1;
    }

    constexpr int            WORKERS = 4;
    std::atomic<bool>        stop{false};
    std::vector<std::thread> workers;
    workers.reserve(WORKERS);

    for (int i = 0; i < WORKERS; ++i) {
        workers.emplace_back([&] {
            while (not stop.load(std::memory_order_acquire)) {
                ebe_result result = EBE_RESULT_REJECTED;
                const auto status = ebe_execute_next(bus, &result);
                if (status == EBE_STATUS_EMPTY) {
                    if (doneFlag.done.load(std::memory_order_acquire)) {
                        break;
                    }
                    std::this_thread::yield();
                    continue;
                }
                if (status != EBE_STATUS_OK) {
                    std::cerr << "ebe_execute_next failed: " << status << '\n';
                    break;
                }
            }
        });
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (not doneFlag.done.load(std::memory_order_acquire)
           and std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    stop.store(true, std::memory_order_release);
    for (auto& worker : workers) {
        worker.join();
    }

    uint64_t pending = 0;
    ebe_pending_count(bus, &pending);

    const bool success = doneFlag.done.load(std::memory_order_acquire) and pending == 0;
    if (not success) {
        std::cerr << "demo did not finish: done=" << doneFlag.done.load() << " pending=" << pending << '\n';
    }

    ebe_bus_destroy(bus);
    return success ? 0 : 1;
}
