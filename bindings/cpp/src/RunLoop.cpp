#include "packetmux/sdk/RunLoop.h"

#include <algorithm>

namespace packetmux::sdk {
namespace {

// Past this, a deadline could overflow the clock. It is about 30 years.
constexpr uint64_t MAX_DELAY_MS = 1'000'000'000'000U;

}  // namespace

RunLoop::~RunLoop() {
  destroyTasks();
  // Freeing a callback can run destructors that post or start a timer.
  while (!m_timers.empty()) {
    const Callback callback = std::move(m_timers.begin()->second);
    m_timers.erase(m_timers.begin());
  }
  while (!takeReady().empty()) {
  }
}

void RunLoop::run() {
  while (true) {
    {
      std::unique_lock<std::mutex> lock(m_mutex);
      const auto awake = [this] { return m_stopping || !m_ready.empty(); };
      if (m_timers.empty()) {
        m_wake.wait(lock, awake);
      } else {
        m_wake.wait_until(lock, m_timers.begin()->first.first, awake);
      }
      if (m_stopping) {
        m_stopping = false;
        return;
      }
    }
    for (const Callback& callback : takeReady()) {
      callback();
    }
    runDueTimers();
  }
}

void RunLoop::stop() {
  {
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_stopping = true;
  }
  m_wake.notify_one();
}

void RunLoop::post(Callback i_callback) {
  {
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_ready.push_back(std::move(i_callback));
  }
  m_wake.notify_one();
}

uint64_t RunLoop::startTimer(const uint64_t i_delayMs, Callback i_callback) {
  const uint64_t timerId = m_nextTimerId++;
  const TimePoint deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(std::min(i_delayMs, MAX_DELAY_MS));
  m_timers.emplace(std::pair(deadline, timerId), std::move(i_callback));
  m_timerDeadlines.emplace(timerId, deadline);
  return timerId;
}

void RunLoop::cancelTimer(const uint64_t i_timerId) {
  const auto found = m_timerDeadlines.find(i_timerId);
  if (found != m_timerDeadlines.end()) {
    m_timers.erase(std::pair(found->second, i_timerId));
    m_timerDeadlines.erase(found);
  }
}

Task<void> RunLoop::stopAfter(const Signal& i_finished) {
  co_await i_finished.wait();
  stop();
}

std::deque<EventLoop::Callback> RunLoop::takeReady() {
  const std::lock_guard<std::mutex> lock(m_mutex);
  return std::exchange(m_ready, {});
}

void RunLoop::runDueTimers() {
  // One at a time, because a callback can cancel the next one. The time is read
  // once, so a timer that restarts itself cannot hold the loop.
  const TimePoint now = std::chrono::steady_clock::now();
  while (!m_timers.empty() && m_timers.begin()->first.first <= now) {
    const auto first = m_timers.begin();
    const Callback callback = std::move(first->second);
    m_timerDeadlines.erase(first->first.second);
    m_timers.erase(first);
    callback();
  }
}

}  // namespace packetmux::sdk
