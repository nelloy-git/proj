#include "Subscriber.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace {

using ::testing::Return;

class MockSubscriber {
public:
    MOCK_METHOD(ebe::Result, processEvent, (int), ());
};

class MockNoArgSubscriber {
public:
    MOCK_METHOD(ebe::Result, processEvent, (), ());
};

static_assert(ebe::Subscriber<MockSubscriber, int>, "a mock with a matching processEvent must satisfy the concept");
static_assert(ebe::Subscriber<MockNoArgSubscriber>, "a mock without arguments must satisfy the concept");

template <ebe::Subscriber<int> T>
ebe::Result dispatch(T& subscriber, int event) {
    return subscriber.processEvent(event);
}

TEST(SubscriberConcept, RejectsSubscribersWithWrongSignature) {
    struct WrongReturn {
        int processEvent(int) {
            return 0;
        }
    };
    struct OtherEvent { };
    struct WrongArgument {
        ebe::Result processEvent(OtherEvent) {
            return ebe::Result::COMPLETE;
        }
    };

    static_assert(not ebe::Subscriber<WrongReturn, int>, "a subscriber must return ebe::Result");
    static_assert(not ebe::Subscriber<WrongArgument, int>, "a subscriber must accept the event argument type");
}

TEST(SubscriberTest, DispatchesEventToMock) {
    MockSubscriber mock;

    EXPECT_CALL(mock, processEvent(42)).WillOnce(Return(ebe::Result::COMPLETE));
    EXPECT_CALL(mock, processEvent(7)).WillOnce(Return(ebe::Result::RESCHEDULE));

    EXPECT_EQ(dispatch(mock, 42), ebe::Result::COMPLETE);
    EXPECT_EQ(dispatch(mock, 7), ebe::Result::RESCHEDULE);
}

TEST(SubscribtionTest, AcceptsSubscriberSatisfyingTheConcept) {
    MockNoArgSubscriber mock;

    EXPECT_CALL(mock, processEvent()).WillOnce(Return(ebe::Result::REPEAT));

    ebe::Subscribtion<MockNoArgSubscriber> subscription{&mock};

    EXPECT_EQ(mock.processEvent(), ebe::Result::REPEAT);
}

}  // namespace
