# PacketMux for C++

Many byte streams over one connection, with a session that survives reconnects.

You bring the connection, such as a TCP socket or a WebSocket. PacketMux handles the handshake,
keepalive, reconnecting, backpressure and a clean close. It is for desktop applications, uses C++20
coroutines on an event loop, and depends only on the standard library.

```cpp
#include "packetmux/Sdk.h"

using namespace packetmux::sdk;

Task<void> run(const Dial dial) {
  const auto client = co_await Client::connect(dial);
  const auto stream = co_await client->openStream("echo");
  co_await stream->write("hello");
  const std::optional<Bytes> reply = co_await stream->read();
  co_await client->close();
}

RunLoop loop;
loop.runUntilComplete(run(dial));
```

A complete client and server over TCP are in [example/](example/).

## Add it to a project

```cmake
add_subdirectory(packetmux)  # or FetchContent
target_link_libraries(my_app PRIVATE packetmux::sdk)
```

It needs CMake 3.23, exceptions, and a static build: `BUILD_SHARED_LIBS` exports only the C ABI, so
the SDK is left out of it.

## 1. Choose an event loop

Everything runs on one thread, the one that runs the loop. Only `EventLoop::post` may be called from
another thread. The loop must outlive every SDK object on it.

- **`RunLoop`** is included. `runUntilComplete(task)` runs one task to its end, and `run()` runs until
  `stop()`.
- **Your own**, such as Qt, Asio or libuv: derive from `EventLoop`, and implement `post`,
  `startTimer` and `cancelTimer`. Call `destroyTasks()` in the destructor.

`RunLoop` has tasks and timers. It cannot wait on sockets, because the standard library cannot.

## 2. Implement a Transport

A `Transport` is one connection that delivers whole messages, reliably and in order.

If your connection calls back, usually from its own thread, derive from `PushTransport`:

| You implement | Runs on | What it must do |
|---|---|---|
| `sendMessage(message)` | The loop | Queue one message. It must not block |
| `closeSource()` | The loop | Close the connection. Called once |
| `bufferedAmount()` | The loop | Bytes accepted and not yet on the wire |

| You call | From | When |
|---|---|---|
| `handleMessage(message)` | Any thread | A whole message has arrived |
| `handleClose(reason)` | Any thread | The connection has closed |
| `handleBufferLow()` | Any thread | Optional. The send buffer has drained |

[example/TcpTransport.cpp](example/TcpTransport.cpp) does this with blocking sockets on two threads. If
your connection already works with coroutines on the loop, derive from `Transport` instead.

`maxMessageSize()` is 1 MiB unless you override it, and must be at least 32 773 with the default limits.

Check yours with the tests the SDK uses, from `packetmux/sdk/Testing.h` in `packetmux::sdk_testing`:

```cpp
loop.runUntilComplete(TransportChecks::runAll(makeConnectedPair));
```

## 3. Connect a client

```cpp
const Dial dial = [&loop](const std::string sessionId) -> Task<std::shared_ptr<Transport>> {
  co_return TcpTransport::connect(loop, "127.0.0.1", 8765);
};
ClientOptions options;
options.connectTimeoutMs = 5000;
const std::shared_ptr<Client> client = co_await Client::connect(dial, options);
```

The SDK calls `dial` to connect, and again after every lost connection. It stops when you close the
client, the server ends the session, or `dial` throws `GiveUp`. Any other exception is a failed attempt.

- `close()` ends the session and waits until the transport has closed. Dropping the last copy of the
  pointer from `connect` also closes it, without waiting.
- `state()`, `onStateChange(listener)`, `waitClosed()` and `closeError()` tell you what happened.
- After `SessionNotFound`, connect again for a new session.

## 4. Use streams

```cpp
co_await stream->write(bytes);      // returns once every byte is queued
co_await stream->sendEof();         // we are done writing
while (std::optional<Bytes> chunk = co_await stream->read()) {
  use(*chunk);
}
const ReasonCode code = co_await stream->waitClosed();  // REASON_CODE_OK is a clean close
```

- Streams do not survive a lost connection. They fail with `StreamReset`, and you open new ones.
- A stream that is not read stalls after 256 KiB, and the others carry on. If the peer replies while
  you write, as an echo does, read in another task.
- Dropping the pointer does not close the stream. Call `reset()`, or finish both directions.

## 5. Run a server

```cpp
Task<void> echo(const IncomingStream request) {
  const auto stream = request.accept();
  while (std::optional<Bytes> chunk = co_await stream->read()) {
    co_await stream->write(std::move(*chunk));
  }
}

ServerOptions options;
options.handlers.add("echo", echo);
options.authorize = authorize;  // returns who the peer is, or throws Refuse
const std::shared_ptr<Server> server = Server::create(options);

// For each connection you accept, on the loop's thread:
Async::spawn(loop, server->serve(transport, context));
```

Without `authorize`, anyone who knows a session ID can take that session over.

A client can have handlers too, in `ClientOptions::handlers`, for streams the server opens.

## Typed params

```cpp
struct Greet {
  std::string name;
  bool shout = false;
};
const auto GREET = StreamType<Greet>("greet")
                       .field("name", &Greet::name)
                       .field("shout", &Greet::shout, false);  // a default

const Greet alice{.name = "alice"};
co_await client->openStream(GREET, alice);

options.handlers.add(GREET, [](const IncomingStream request, const Greet greet) -> Task<void> { ... });
```

The same type works in Python and TypeScript, if the field names match exactly.

## Coroutine rules

- **Take parameters by value.** A coroutine copies its parameters, but not what a reference points to.
- **A lambda with captures must outlive its coroutine.** The SDK keeps the handlers, `dial` and
  `authorize` you give it. For anything you spawn, prefer a function with parameters.
- **A `Task` does nothing until** you `co_await` it or give it to `Async::spawn`.
- **Cancelling frees the coroutine.** `JoinHandle::cancel()` runs its destructors, and nothing after
  the current `co_await`. No exception is thrown inside it, so clean up in destructors, not in `catch`.
- **`co_await` accepts only `Task` and `Signal`.** To wait for a callback API, make a `Signal`, and
  `post` a call to `set()`.

`Async::timeout(task, ms)` and `Async::sleep(ms)` cover most of the rest.

## Tests

```sh
cmake -S . -B build/tests && cmake --build build/tests --parallel
ctest --test-dir build/tests
```

They run the params, transport and async layers of [conformance/](../../conformance/README.md).
