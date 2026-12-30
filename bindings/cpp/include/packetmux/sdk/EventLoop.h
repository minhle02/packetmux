#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>

namespace packetmux::sdk {

class TaskContext;

/**
 * What the SDK needs from an event loop. Use RunLoop, or implement these three
 * methods over the loop the application already has, such as Qt, Asio or libuv.
 *
 * All SDK objects belong to the thread that runs the loop. Only post() may be
 * called from another thread. The loop must outlive every SDK object on it.
 */
class EventLoop {
 public:
  using Callback = std::function<void()>;

  EventLoop() = default;
  virtual ~EventLoop();
  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;

  // Runs the callback later on the loop's thread, in the order posted. It must
  // never run the callback before returning. Safe to call from any thread.
  virtual void post(Callback i_callback) = 0;

  // Runs the callback once, after at least this long. Returns an ID.
  virtual uint64_t startTimer(const uint64_t i_delayMs,
                              Callback i_callback) = 0;
  // The callback does not run after this returns. An ID that has already fired
  // is ignored.
  virtual void cancelTimer(const uint64_t i_timerId) = 0;

 protected:
  // Frees every coroutine that has not finished. A derived class calls this in
  // its destructor, while the methods above still work.
  void destroyTasks();

 private:
  friend class TaskContext;

  std::unordered_map<TaskContext*, std::shared_ptr<TaskContext>> m_tasks;
  bool m_destroying = false;
};

}  // namespace packetmux::sdk
