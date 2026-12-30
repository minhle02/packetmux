#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#include "packetmux/sdk/Async.h"
#include "packetmux/sdk/AsyncMutex.h"
#include "packetmux/sdk/RunLoop.h"

namespace packetmux::sdk {
namespace {

/**
 * Counts how many of its scopes are open, to see coroutine frames being freed.
 */
class Scope {
 public:
  explicit Scope(int32_t* const o_open) : m_open(o_open) { ++*m_open; }
  ~Scope() { --*m_open; }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  int32_t* const m_open;
};

Task<int32_t> addOne(const int32_t i_value) { co_return i_value + 1; }

Task<void> waitForever(int32_t* const o_open) {
  const Scope scope(o_open);
  const Signal never;
  co_await never.wait();
}

Task<void> nestedWait(int32_t* const o_open) {
  const Scope scope(o_open);
  co_await waitForever(o_open);
}

TEST(AsyncTest, ReturnsAValueThroughNestedTasks) {
  RunLoop loop;
  const auto body = []() -> Task<int32_t> {
    co_return co_await addOne(co_await addOne(1));
  };
  EXPECT_EQ(loop.runUntilComplete(body()), 3);
}

TEST(AsyncTest, ThrowsThroughNestedTasks) {
  RunLoop loop;
  const auto fail = []() -> Task<void> {
    throw GiveUp("no");
    co_return;
  };
  const auto body = [&fail]() -> Task<void> { co_await fail(); };
  EXPECT_THROW(loop.runUntilComplete(body()), GiveUp);
}

// Without the trampoline in TaskContext this would overflow the stack.
TEST(AsyncTest, ManyTasksThatDoNotWaitKeepTheStackFlat) {
  RunLoop loop;
  const auto body = []() -> Task<int32_t> {
    int32_t value = 0;
    while (value < 1'000'000) {
      value = co_await addOne(value);
    }
    co_return value;
  };
  EXPECT_EQ(loop.runUntilComplete(body()), 1'000'000);
}

TEST(AsyncTest, CancellingFreesEveryNestedCoroutine) {
  RunLoop loop;
  int32_t open = 0;
  const auto body = [&loop, &open]() -> Task<void> {
    const JoinHandle<void> task = Async::spawn(loop, nestedWait(&open));
    co_await Async::sleep(1U);
    EXPECT_EQ(open, 2);
    task.cancel();
    bool cancelled = false;
    try {
      co_await task.join();
    } catch (const Cancelled&) {
      cancelled = true;
    }
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(open, 0);
  };
  loop.runUntilComplete(body());
}

TEST(AsyncTest, ATaskThatCancelsItselfStopsAtTheNextWait) {
  RunLoop loop;
  JoinHandle<void> task;
  bool reachedWait = false;
  bool passedWait = false;
  const auto selfCancel = [&]() -> Task<void> {
    task.cancel();
    reachedWait = true;
    co_await Async::sleep(0U);
    passedWait = true;
  };
  const auto body = [&]() -> Task<void> {
    task = Async::spawn(loop, selfCancel());
    co_await task.finished().wait();
  };
  loop.runUntilComplete(body());
  EXPECT_TRUE(reachedWait);
  EXPECT_FALSE(passedWait);
}

TEST(AsyncTest, ATimeoutFreesTheTaskBeforeItThrows) {
  RunLoop loop;
  int32_t open = 0;
  const auto body = [&open]() -> Task<void> {
    bool timedOut = false;
    try {
      co_await Async::timeout(nestedWait(&open), 5U);
    } catch (const TimedOut&) {
      timedOut = true;
      EXPECT_EQ(open, 0);
    }
    EXPECT_TRUE(timedOut);
  };
  loop.runUntilComplete(body());
}

TEST(AsyncTest, CancellingTheCallerCancelsATimeout) {
  RunLoop loop;
  int32_t open = 0;
  const auto body = [&loop, &open]() -> Task<void> {
    const JoinHandle<void> task =
        Async::spawn(loop, Async::timeout(nestedWait(&open), 60'000U));
    co_await Async::sleep(2U);
    EXPECT_EQ(open, 2);
    task.cancel();
    co_await task.finished().wait();
    EXPECT_EQ(open, 0);
  };
  loop.runUntilComplete(body());
}

TEST(AsyncTest, DestroyingTheLoopFreesUnfinishedTasks) {
  int32_t open = 0;
  {
    RunLoop loop;
    Async::spawn(loop, nestedWait(&open));
    loop.runUntilComplete(Async::sleep(1U));
    EXPECT_EQ(open, 2);
  }
  EXPECT_EQ(open, 0);
}

TEST(AsyncTest, AWokenWaiterStaysAwakeWhenTheSignalClears) {
  RunLoop loop;
  Signal signal;
  const auto wait = [&signal]() -> Task<void> { co_await signal.wait(); };
  const auto body = [&]() -> Task<void> {
    const JoinHandle<void> task = Async::spawn(loop, wait());
    co_await Async::sleep(1U);
    signal.set();
    signal.clear();
    co_await Async::timeout(task.join(), 1'000U);
  };
  loop.runUntilComplete(body());
}

TEST(AsyncTest, AMutexIsFairAndSkipsCancelledWaiters) {
  RunLoop loop;
  const AsyncMutex mutex;
  std::vector<std::string> order;
  const auto use = [&](const std::string i_name) -> Task<void> {
    const AsyncMutex::Guard lock = co_await mutex.lock();
    order.push_back(i_name);
    co_await Async::sleep(2U);
  };
  const auto body = [&]() -> Task<void> {
    const JoinHandle<void> a = Async::spawn(loop, use("a"));
    const JoinHandle<void> b = Async::spawn(loop, use("b"));
    const JoinHandle<void> c = Async::spawn(loop, use("c"));
    co_await Async::sleep(0U);
    b.cancel();
    co_await a.join();
    co_await c.join();
  };
  loop.runUntilComplete(body());
  EXPECT_EQ(order, (std::vector<std::string>{"a", "c"}));
}

// The holder has let go, but the next one has not run yet when it is cancelled.
TEST(AsyncTest, AMutexSurvivesCancellingTheNextHolder) {
  RunLoop loop;
  const AsyncMutex mutex;
  const auto take = [&mutex]() -> Task<void> {
    const AsyncMutex::Guard lock = co_await mutex.lock();
  };
  const auto body = [&]() -> Task<void> {
    JoinHandle<void> next;
    JoinHandle<void> last;
    {
      const AsyncMutex::Guard lock = co_await mutex.lock();
      next = Async::spawn(loop, take());
      last = Async::spawn(loop, take());
      co_await Async::sleep(1U);
    }
    next.cancel();
    co_await Async::timeout(last.join(), 1'000U);
  };
  loop.runUntilComplete(body());
}

TEST(RunLoopTest, RunsPostsFromAnotherThreadInOrder) {
  RunLoop loop;
  std::vector<int32_t> seen;
  std::thread source([&loop, &seen] {
    for (int32_t value = 0; value < 1'000; ++value) {
      loop.post([&seen, value] { seen.push_back(value); });
    }
    loop.post([&loop] { loop.stop(); });
  });
  loop.run();
  source.join();
  std::vector<int32_t> expected(1'000U);
  std::iota(expected.begin(), expected.end(), 0);
  EXPECT_EQ(seen, expected);
}

TEST(RunLoopTest, ATimerCanCancelAnotherThatIsAlsoDue) {
  RunLoop loop;
  bool ran = false;
  uint64_t second = 0U;
  loop.startTimer(0U, [&] { loop.cancelTimer(second); });
  second = loop.startTimer(0U, [&ran] { ran = true; });
  loop.startTimer(5U, [&loop] { loop.stop(); });
  loop.run();
  EXPECT_FALSE(ran);
}

}  // namespace
}  // namespace packetmux::sdk
