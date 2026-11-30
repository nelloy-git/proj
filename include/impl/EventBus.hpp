#pragma once

#include "../detail/MpmcQueue.hpp"
#include "EventRegistry.hpp"
#include "ModuleRegistry.hpp"
#include "Payload.hpp"
#include "SchemaRegistry.hpp"
#include "StringRegistry.hpp"
#include "Subscriber.hpp"
#include "SubscriberRecord.hpp"
#include "SubscriberRegistry.hpp"
#include "SubscriberRoutes.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ebe::impl {

/// Aggregated outcome of EventBus::publish().
struct PublishReport {
    std::size_t queued{0};    ///< Entries appended to a subscriber mailbox.
    std::size_t skipped{0};   ///< Routes that disappeared before the entry was queued.
    std::size_t rejected{0};  ///< Entries rejected because the payload is invalid.

    [[nodiscard]] constexpr bool ok() const noexcept {
        return skipped == 0 and rejected == 0;
    }

    [[nodiscard]] constexpr std::size_t total() const noexcept {
        return queued + skipped + rejected;
    }
};

/// Aggregated outcome of EventBus::executeNext().
struct BatchReport {
    std::size_t processed{0};     ///< Subscribers that returned Result::COMPLETE.
    std::size_t rejected{0};      ///< Subscribers that returned Result::REJECTED.
    std::size_t unsubscribed{0};  ///< Subscribers that returned Result::UNSUBSCRIBE.
    std::size_t skipped{0};       ///< Entries dropped because the route or subscriber disappeared.

    [[nodiscard]] constexpr bool ok() const noexcept {
        return rejected == 0;
    }

    [[nodiscard]] constexpr std::size_t total() const noexcept {
        return processed + rejected + unsubscribed + skipped;
    }
};

/// Per-worker scratch state. The caller owns one context per worker thread and passes it to
/// executeNext(); the batch buffer is reused across calls to avoid reallocating.
struct WorkerContext {
    std::deque<PublishData> batch;
};

/// Event bus: registration, routing and per-subscriber deferred-delivery mailboxes.
///
/// The bus is the composition root for the individual registries. It owns the string, module,
/// event name, schema, event, subscriber and routing registries.
///
/// Events are identified by the triple (module, event name, internal id). The name-based overloads
/// are convenience wrappers that use a reserved module and internal id, so a caller that does not
/// need modules can keep using plain event names.
///
/// Delivery is per subscriber: publish() appends to the subscriber's mailbox and wakes a worker
/// through the injection queue. executeNext() drains one subscriber's mailbox under its write
/// capture. The caller drives the workers; the bus owns no threads.
class EventBus {
public:
    /// Snapshot of a registered event.
    ///
    /// `schemaId` is kept for source compatibility with the previous API. Events no longer carry a
    /// schema: schema validation was removed from the bus, so the field is always std::nullopt.
    struct EventDescriptor {
        EventId                 id{};
        std::optional<SchemaId> schemaId;
        ModuleId                moduleId{};
        StringId                name{};
        EventInternalId         internalId{};
    };

    using SchemaDescriptor = SchemaRegistry::Descriptor;

    EventBus()  = default;
    ~EventBus() = default;

    EventBus(const EventBus&)            = delete;
    EventBus& operator=(const EventBus&) = delete;
    EventBus(EventBus&&)                 = delete;
    EventBus& operator=(EventBus&&)      = delete;

    /// Module used by the name-based C API, which has no module concept.
    [[nodiscard]] static constexpr ModuleId defaultModule() noexcept {
        return ModuleId{0};
    }

    /// Internal id used by the name-based C API, which has no internal-id concept.
    [[nodiscard]] static constexpr EventInternalId defaultInternalId() noexcept {
        return EventInternalId{0};
    }

    // --- strings -----------------------------------------------------------------------------------

    [[nodiscard]] std::optional<StringId> internString(std::string_view str) {
        const auto result = strings_.intern(str);
        if (not result.has_value()) {
            return std::nullopt;
        }
        return result->id;
    }

    [[nodiscard]] std::optional<StringId> findString(std::string_view str) const {
        return strings_.find(str);
    }

    [[nodiscard]] std::size_t stringCount() const {
        return strings_.size();
    }

    // --- modules -----------------------------------------------------------------------------------

    [[nodiscard]] std::optional<ModuleId> registerModule(StringId name) {
        if (not strings_.contains(name)) {
            return std::nullopt;
        }
        return modules_.intern(name);
    }

    [[nodiscard]] std::optional<StringId> unregisterModule(ModuleId module) {
        return modules_.release(module);
    }

    [[nodiscard]] std::optional<ModuleId> findModule(StringId name) const {
        return modules_.find(name);
    }

    [[nodiscard]] std::size_t moduleCount() const {
        return modules_.size();
    }

    // --- schemas -----------------------------------------------------------------------------------

    [[nodiscard]] std::optional<SchemaId> registerSchema(ModuleId                      module,
                                                         StringId                      name,
                                                         std::span<const std::uint8_t> binarySchema) {
        return schemas_.add(module, name, binarySchema);
    }

    [[nodiscard]] std::optional<SchemaDescriptor> unregisterSchema(SchemaId schema) {
        return schemas_.release(schema);
    }

    [[nodiscard]] std::optional<SchemaId> findSchema(ModuleId module, StringId name) const {
        return schemas_.find(module, name);
    }

    [[nodiscard]] std::vector<StringId> moduleSchemaNames(ModuleId module) const {
        return schemas_.listSchemaNames(module);
    }

    [[nodiscard]] std::optional<SchemaDescriptor> describeSchema(SchemaId schema) const {
        return schemas_.describe(schema);
    }

    [[nodiscard]] std::optional<bool> schemasEqual(SchemaId lhs, SchemaId rhs) const {
        return schemas_.equal(lhs, rhs);
    }

    [[nodiscard]] bool containsSchema(SchemaId schema) const {
        return schemas_.contains(schema);
    }

    [[nodiscard]] std::size_t schemaCount() const {
        return schemas_.size();
    }

    [[nodiscard]] std::optional<std::uint64_t> schemaFingerprint(SchemaId schema) const {
        const auto descriptor = schemas_.describe(schema);
        if (not descriptor.has_value()) {
            return std::nullopt;
        }
        return descriptor->fingerprint;
    }

    [[nodiscard]] std::optional<SchemaId> findSchemaByFingerprint(std::uint64_t fingerprint) const {
        return schemas_.findByFingerprint(fingerprint);
    }

    // --- events ------------------------------------------------------------------------------------

    [[nodiscard]] std::optional<EventId> registerEvent(ModuleId module, StringId name, EventInternalId internalId) {
        if (not strings_.contains(name)) {
            return std::nullopt;
        }

        return events_.add(module, name, internalId);
    }

    [[nodiscard]] bool unregisterEvent(EventId event) {
        const auto descriptor = events_.release(event);
        if (not descriptor.has_value()) {
            return false;
        }

        routes_.removeEvent(event);
        routesVersion_.fetch_add(1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::optional<EventId> findEvent(ModuleId module, StringId name, EventInternalId internalId) const {
        return events_.find(module, name, internalId);
    }

    [[nodiscard]] std::optional<EventDescriptor> describe(EventId event) const {
        const auto descriptor = events_.describe(event);
        if (not descriptor.has_value()) {
            return std::nullopt;
        }

        return EventDescriptor{
            .id         = descriptor->eventId,
            .schemaId   = std::nullopt,
            .moduleId   = descriptor->moduleId,
            .name       = descriptor->name,
            .internalId = descriptor->internalId,
        };
    }

    /// @return the names of the events registered in `module`.
    [[nodiscard]] std::vector<StringId> moduleEventNames(ModuleId module) const {
        return events_.listEventNames(module);
    }

    /// Compatibility alias for the previous name of moduleEventNames().
    [[nodiscard]] std::vector<StringId> eventNames(ModuleId module) const {
        return moduleEventNames(module);
    }

    [[nodiscard]] std::size_t eventCount() const {
        return events_.size();
    }

    // --- subscribers -------------------------------------------------------------------------------

    [[nodiscard]] std::optional<SubscriberId> registerSubscriber(void*                     userData,
                                                                 SubscriberProcessFn       process,
                                                                 Subscriber<>::OnDestroyFn onDestroy = nullptr) {
        return subscribers_.add(userData, process, onDestroy);
    }

    [[nodiscard]] bool unregisterSubscriber(SubscriberId subscriber) {
        if (not subscribers_.remove(subscriber)) {
            return false;
        }
        routes_.removeSubscriber(subscriber);
        routesVersion_.fetch_add(1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool subscribe(EventId event, SubscriberId subscriber) {
        if (not events_.describe(event).has_value()) {
            return false;
        }
        auto record = subscribers_.find(subscriber);
        if (record == nullptr) {
            return false;
        }
        if (not routes_.subscribe(event, subscriber, std::move(record))) {
            return false;
        }
        routesVersion_.fetch_add(1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool unsubscribe(EventId event, SubscriberId subscriber) {
        if (not events_.describe(event).has_value()) {
            return false;
        }
        if (not routes_.unsubscribe(event, subscriber)) {
            return false;
        }
        routesVersion_.fetch_add(1, std::memory_order_release);
        return true;
    }

    // --- publishing --------------------------------------------------------------------------------

    /// Copies `payload` once and appends one mailbox entry per subscriber of `event`.
    ///
    /// @return std::nullopt if the event is unknown; otherwise the per-subscriber outcome.
    [[nodiscard]] std::optional<PublishReport> publish(EventId event, Payload payload) {
        const auto*   routes = routesSnapshot(event);
        PublishReport report;
        if (routes == nullptr or routes->empty()) {
            // No routes: distinguish an unknown event from a registered event without subscribers.
            if (not events_.describe(event).has_value()) {
                return std::nullopt;
            }
            return report;
        }

        if (payload.data == nullptr and payload.size != 0) {
            report.rejected = routes->size();
            return report;
        }

        // Large payloads are copied once and shared by every subscriber entry; small ones are
        // copied into each slot, which is cheaper than a heap allocation plus a pointer chase.
        std::shared_ptr<const std::vector<std::uint8_t>> sharedBuffer;
        if (payload.size > PublishData::INLINE_PAYLOAD_CAPACITY) {
            sharedBuffer = std::make_shared<const std::vector<std::uint8_t>>(payload.data, payload.data + payload.size);
        }

        for (const auto& route : *routes) {
            if (route->dead.load(std::memory_order_acquire)) {
                ++report.skipped;
                continue;
            }

            auto record = route->record.lock();
            if (record == nullptr or not record->storage->isAlive()) {
                ++report.skipped;
                continue;
            }

            PublishData entry;
            entry.event = event;
            entry.route = route;
            entry.size  = payload.size;
            if (payload.size <= PublishData::INLINE_PAYLOAD_CAPACITY) {
                if (payload.size != 0) {
                    std::memcpy(entry.inlineData.data(), payload.data, payload.size);
                }
            } else {
                entry.heap = sharedBuffer;
            }

            {
                std::lock_guard lg{record->mailbox.mutex};
                record->mailbox.queue.push_back(std::move(entry));
            }
            ++report.queued;

            if (not record->queued.load(std::memory_order_relaxed) and
                not record->queued.exchange(true, std::memory_order_acq_rel)) {
                pushInjection(std::move(record));
            }
        }

        return report;
    }

    /// Publishes an already immutable, shared payload without copying it.
    ///
    /// @return std::nullopt if the event is unknown; otherwise the per-subscriber outcome.
    [[nodiscard]] std::optional<PublishReport> publish(EventId                                          event,
                                                       std::shared_ptr<const std::vector<std::uint8_t>> payload) {
        const auto*   routes = routesSnapshot(event);
        PublishReport report;
        if (routes == nullptr or routes->empty()) {
            // No routes: distinguish an unknown event from a registered event without subscribers.
            if (not events_.describe(event).has_value()) {
                return std::nullopt;
            }
            return report;
        }

        const auto size = payload ? payload->size() : 0;
        if (size > std::numeric_limits<std::uint32_t>::max()) {
            report.rejected = routes->size();
            return report;
        }

        for (const auto& route : *routes) {
            if (route->dead.load(std::memory_order_acquire)) {
                ++report.skipped;
                continue;
            }

            auto record = route->record.lock();
            if (record == nullptr or not record->storage->isAlive()) {
                ++report.skipped;
                continue;
            }

            PublishData entry;
            entry.event = event;
            entry.route = route;
            entry.size  = static_cast<std::uint32_t>(size);
            entry.heap  = payload;

            {
                std::lock_guard lg{record->mailbox.mutex};
                record->mailbox.queue.push_back(std::move(entry));
            }
            ++report.queued;

            if (not record->queued.load(std::memory_order_relaxed) and
                not record->queued.exchange(true, std::memory_order_acq_rel)) {
                pushInjection(std::move(record));
            }
        }

        return report;
    }

    // --- execution ---------------------------------------------------------------------------------

    /// Processes one subscriber's mailbox.
    ///
    /// Pops a record from the injection queue, takes its write capture, swaps the pending batch out
    /// of the mailbox and runs the callbacks. The batch is bounded by a time slice; the unprocessed
    /// tail is swapped back to the front of the mailbox so per-subscriber FIFO is preserved.
    ///
    /// @return the batch outcome; an empty report means there was no work (or the subscriber was
    ///         busy and the record was put back).
    [[nodiscard]] BatchReport executeNext(WorkerContext& ctx) {
        auto record = popInjection();
        if (record == nullptr) {
            return {};
        }
        return executeRecord(std::move(record), ctx);
    }

    /// Drains the injection queue and every mailbox. Intended for single-threaded use.
    [[nodiscard]] BatchReport executeAll() {
        WorkerContext ctx;
        BatchReport   total;

        for (;;) {
            auto record = popInjection();
            if (record == nullptr) {
                break;
            }

            const auto report = executeRecord(std::move(record), ctx);
            if (report.total() == 0) {
                // The record was dead or busy; it was dropped or put back. Yield and retry.
                std::this_thread::yield();
                continue;
            }
            total.processed    += report.processed;
            total.rejected     += report.rejected;
            total.unsubscribed += report.unsubscribed;
            total.skipped      += report.skipped;
        }

        return total;
    }


    // --- introspection -----------------------------------------------------------------------------

    [[nodiscard]] bool hasEvent(EventId event) const {
        return events_.describe(event).has_value();
    }

    [[nodiscard]] bool hasSubscriber(SubscriberId subscriber) const {
        return subscribers_.contains(subscriber);
    }

    [[nodiscard]] std::size_t subscriberCount(EventId event) const {
        return routes_.subscriberCount(event);
    }

private:
    /// Per-thread cache of the last route snapshot. The routing table is read-mostly: subscribe and
    /// unsubscribe bump `routesVersion_`, so a cached snapshot is reused until the table changes.
    struct RouteCache {
        const EventBus*                                    owner{nullptr};
        std::uint64_t                                      instanceId{0};
        EventId                                            event{};
        std::uint64_t                                      version{0};
        std::shared_ptr<const SubscriberRoutes::RouteList> routes;
    };

    /// @return the current route snapshot for `event`, or nullptr when the event has no routes.
    ///
    /// The returned pointer stays valid until the next call on the same thread, because the cache
    /// owns the snapshot. publish() calls this once and iterates the result.
    [[nodiscard]] const SubscriberRoutes::RouteList* routesSnapshot(EventId event) const {
        thread_local RouteCache cache;

        const auto version = routesVersion_.load(std::memory_order_acquire);
        if (cache.owner == this and cache.instanceId == instanceId_ and cache.event == event and
            cache.version == version) {
            return cache.routes.get();
        }

        auto routes = routes_.routesOf(event);
        cache       = RouteCache{this, instanceId_, event, version, std::move(routes)};
        return cache.routes.get();
    }

    /// Pushes a record onto the injection queue.
    ///
    /// The lock-free queue is the common path; the mutex-protected deque is only used when the
    /// queue is full (more pending records than INJECTION_CAPACITY), which requires that many
    /// subscribers to have work at the same time.
    void pushInjection(std::shared_ptr<Record> record) {
        if (injectionQueue_.tryPush(std::move(record))) {
            return;
        }

        std::lock_guard lg{injectionMutex_};
        injectionOverflow_.push_back(std::move(record));
        overflowPending_.store(true, std::memory_order_release);
    }

    /// Pops one record, or returns nullptr when both queues are empty.
    [[nodiscard]] std::shared_ptr<Record> popInjection() {
        if (auto record = injectionQueue_.tryPop()) {
            return std::move(*record);
        }

        if (not overflowPending_.load(std::memory_order_acquire)) {
            return nullptr;
        }

        std::lock_guard lg{injectionMutex_};
        if (injectionOverflow_.empty()) {
            overflowPending_.store(false, std::memory_order_relaxed);
            return nullptr;
        }

        auto record = std::move(injectionOverflow_.front());
        injectionOverflow_.pop_front();
        if (injectionOverflow_.empty()) {
            overflowPending_.store(false, std::memory_order_relaxed);
        }
        return record;
    }

    /// Processes one record: takes the write capture, drains its mailbox and re-queues it.
    [[nodiscard]] BatchReport executeRecord(std::shared_ptr<Record> record, WorkerContext& ctx) {
        if (not record->storage->isAlive()) {
            record->queued.store(false, std::memory_order_release);
            return {};
        }

        auto capture = record->storage->tryCaptureWrite();
        if (not capture.has_value()) {
            // Busy: put the record back and let the caller yield.
            pushInjection(std::move(record));
            return {};
        }

        if (not record->storage->isAlive()) {
            record->queued.store(false, std::memory_order_release);
            return {};
        }

        ctx.batch.clear();
        {
            std::lock_guard lg{record->mailbox.mutex};
            ctx.batch.swap(record->mailbox.queue);
        }

        BatchReport report;
        if (ctx.batch.empty()) {
            capture.reset();
            finishBatch(std::move(record));
            return report;
        }

        // A batch that cannot reach the first time check does not need the clock at all. This is the
        // common case when producers fan out one event per subscriber per round.
        const bool  checkTime  = ctx.batch.size() > TIME_CHECK_INTERVAL;
        const auto  deadline   = checkTime ? std::chrono::steady_clock::now() + TIME_SLICE
                                           : std::chrono::steady_clock::time_point{};
        std::size_t sinceCheck = 0;
        std::size_t consumed   = 0;
        bool        timeSliced = false;

        for (auto it = ctx.batch.begin(); it != ctx.batch.end(); ++it) {
            ++consumed;
            if (it->route->dead.load(std::memory_order_acquire)) {
                ++report.skipped;
                continue;
            }

            const auto payload = it->size == 0 ? Payload{} : Payload{it->data(), it->size};
            const auto result  = capture->process(it->event, payload);

            switch (result) {
                case Result::COMPLETE:
                    ++report.processed;
                    break;
                case Result::REJECTED:
                    ++report.rejected;
                    break;
                case Result::UNSUBSCRIBE:
                    ++report.unsubscribed;
                    static_cast<void>(routes_.unsubscribe(it->event, it->route->subscriber));
                    purgeMailbox(record, it->event);
                    break;
            }

            if (checkTime and ++sinceCheck >= TIME_CHECK_INTERVAL) {
                sinceCheck = 0;
                if (it + 1 != ctx.batch.end() and std::chrono::steady_clock::now() >= deadline) {
                    requeueRemainder(record, ctx.batch, consumed);
                    timeSliced = true;
                    break;
                }
            }
        }

        // Release the exclusive access before waking another worker. Otherwise the next worker
        // observes a busy subscriber, bounces the record back and the workers livelock on it.
        capture.reset();

        if (timeSliced) {
            // The remainder is already back in the mailbox; any worker may pick it up.
            pushInjection(std::move(record));
        } else {
            finishBatch(std::move(record));
        }

        return report;
    }

    /// Clears `queued` and re-queues the record when the mailbox is non-empty.
    ///
    /// The flag is cleared while the mailbox mutex is held, so a producer that pushes after the
    /// check observes `queued == false` and wakes the record itself. When the mailbox is non-empty
    /// the flag stays set and the record is pushed back for any worker to pick up.
    void finishBatch(std::shared_ptr<Record> record) {
        bool nonEmpty = false;
        {
            std::lock_guard lg{record->mailbox.mutex};
            nonEmpty = not record->mailbox.queue.empty();
            if (not nonEmpty) {
                record->queued.store(false, std::memory_order_release);
            }
        }

        if (nonEmpty) {
            pushInjection(std::move(record));
        }
    }

    /// Removes every queued entry of `event` from the mailbox (strict one-shot).
    void purgeMailbox(const std::shared_ptr<Record>& record, EventId event) {
        std::lock_guard lg{record->mailbox.mutex};
        auto&           queue = record->mailbox.queue;
        queue.erase(std::remove_if(queue.begin(),
                                   queue.end(),
                                   [event](const PublishData& entry) { return entry.event == event; }),
                    queue.end());
    }

    /// Returns the unprocessed tail of `batch` to the front of the mailbox, preserving order.
    ///
    /// The processed prefix is dropped and the remainder is swapped in, so the cost is proportional
    /// to the entries processed in this slice plus the entries published while it ran, not to the
    /// size of the remainder. Entries published during the slice are appended after the remainder.
    void requeueRemainder(const std::shared_ptr<Record>& record, std::deque<PublishData>& batch, std::size_t consumed) {
        std::lock_guard lg{record->mailbox.mutex};

        batch.erase(batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(consumed));

        std::deque<PublishData> produced;
        produced.swap(record->mailbox.queue);
        record->mailbox.queue.swap(batch);
        for (auto& entry : produced) {
            record->mailbox.queue.push_back(std::move(entry));
        }
    }

    static constexpr auto        TIME_SLICE          = std::chrono::microseconds{500};
    static constexpr std::size_t TIME_CHECK_INTERVAL = 64;

    StringRegistry strings_;
    ModuleRegistry modules_;
    SchemaRegistry schemas_;
    EventRegistry  events_;

    SubscriberRegistry subscribers_;
    SubscriberRoutes   routes_;

    static constexpr std::size_t INJECTION_CAPACITY = 4096;

    inline static std::atomic<std::uint64_t> nextInstanceId_{1};

    const std::uint64_t instanceId_{nextInstanceId_.fetch_add(1, std::memory_order_relaxed)};
    std::atomic<std::uint64_t> routesVersion_{0};

    ebe::detail::MpmcQueue<std::shared_ptr<Record>, INJECTION_CAPACITY> injectionQueue_;
    mutable std::mutex                                                  injectionMutex_;
    std::deque<std::shared_ptr<Record>>                                 injectionOverflow_;
    std::atomic<bool>                                                   overflowPending_{false};
};

}  // namespace ebe::impl

