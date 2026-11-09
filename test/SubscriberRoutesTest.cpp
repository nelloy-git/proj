#include "impl/SubscriberRoutes.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

namespace {

using ebe::EventId;
using ebe::SubscriberId;
using ebe::impl::SubscriberRoutes;

TEST(SubscriberRoutes, SubscribesAndListsSubscribers) {
    SubscriberRoutes routes;

    EXPECT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    EXPECT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{20u}));

    const std::vector<SubscriberId> expected{SubscriberId{10u}, SubscriberId{20u}};
    EXPECT_EQ(routes.subscribersOf(EventId{1u}), expected);
    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 2u);
    EXPECT_EQ(routes.routeCount(), 1u);
}

TEST(SubscriberRoutes, RejectsDuplicateSubscription) {
    SubscriberRoutes routes;

    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    EXPECT_FALSE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 1u);
}

TEST(SubscriberRoutes, KeepsRoutesPerEvent) {
    SubscriberRoutes routes;

    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    ASSERT_TRUE(routes.subscribe(EventId{2u}, SubscriberId{10u}));

    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 1u);
    EXPECT_EQ(routes.subscriberCount(EventId{2u}), 1u);
    EXPECT_EQ(routes.routeCount(), 2u);
}

TEST(SubscriberRoutes, UnsubscribesAndDropsEmptyRoute) {
    SubscriberRoutes routes;

    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{20u}));

    EXPECT_TRUE(routes.unsubscribe(EventId{1u}, SubscriberId{10u}));
    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 1u);
    EXPECT_EQ(routes.routeCount(), 1u);

    EXPECT_TRUE(routes.unsubscribe(EventId{1u}, SubscriberId{20u}));
    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 0u);
    EXPECT_EQ(routes.routeCount(), 0u);
}

TEST(SubscriberRoutes, RejectsUnknownUnsubscribe) {
    SubscriberRoutes routes;

    EXPECT_FALSE(routes.unsubscribe(EventId{1u}, SubscriberId{10u}));

    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    EXPECT_FALSE(routes.unsubscribe(EventId{1u}, SubscriberId{20u}));
    EXPECT_FALSE(routes.unsubscribe(EventId{2u}, SubscriberId{10u}));
    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 1u);
}

TEST(SubscriberRoutes, RemovesEvent) {
    SubscriberRoutes routes;

    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    ASSERT_TRUE(routes.subscribe(EventId{2u}, SubscriberId{20u}));

    routes.removeEvent(EventId{1u});
    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 0u);
    EXPECT_EQ(routes.subscriberCount(EventId{2u}), 1u);
    EXPECT_EQ(routes.routeCount(), 1u);

    routes.removeEvent(EventId{42u});
    EXPECT_EQ(routes.routeCount(), 1u);
}

TEST(SubscriberRoutes, RemovesSubscriberFromEveryRoute) {
    SubscriberRoutes routes;

    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    ASSERT_TRUE(routes.subscribe(EventId{2u}, SubscriberId{10u}));
    ASSERT_TRUE(routes.subscribe(EventId{2u}, SubscriberId{20u}));

    routes.removeSubscriber(SubscriberId{10u});

    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 0u);
    EXPECT_EQ(routes.subscriberCount(EventId{2u}), 1u);
    EXPECT_EQ(routes.routeCount(), 1u);

    const std::vector<SubscriberId> expected{SubscriberId{20u}};
    EXPECT_EQ(routes.subscribersOf(EventId{2u}), expected);
}

TEST(SubscriberRoutes, RemovesUnknownSubscriberIsNoOp) {
    SubscriberRoutes routes;

    ASSERT_TRUE(routes.subscribe(EventId{1u}, SubscriberId{10u}));
    routes.removeSubscriber(SubscriberId{42u});

    EXPECT_EQ(routes.subscriberCount(EventId{1u}), 1u);
    EXPECT_EQ(routes.routeCount(), 1u);
}

TEST(SubscriberRoutes, ReturnsEmptyForUnknownEvent) {
    SubscriberRoutes routes;

    EXPECT_TRUE(routes.subscribersOf(EventId{42u}).empty());
    EXPECT_EQ(routes.subscriberCount(EventId{42u}), 0u);
    EXPECT_EQ(routes.routeCount(), 0u);
}

}  // namespace
