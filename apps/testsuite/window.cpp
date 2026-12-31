#include "../../library/base-cpp/discipline.h"
#include "../../services/compositor/window-service.h"
#include "../../services/terminal/screen.h"
#include "../shell/model.h"
#include "../ui-demo/application.h"
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <cstring>
#include <description/terminal.h>
#include <drawing/raster.h>
#include <fcntl.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <time.h>
#include <ui/settings/window.h>
#include <unistd.h>
#include <window/fence.h>
#include <window/keymap.h>
#include <window/window.h>

namespace desktop {
namespace {

struct Signal {
  base::Executor &executor;
  bool signaled = false;
  std::coroutine_handle<> waiter;
  bool await_ready() const { return signaled; }
  void await_suspend(std::coroutine_handle<> continuation) { waiter = continuation; }
  void await_resume() { signaled = false; }
  void set() {
    signaled = true;
    if (waiter) {
      auto ready = std::exchange(waiter, {});
      executor.ready(ready);
    }
  }
};

// Buffers drawn on the GPU stood in for by raster memory, so attaching them can be checked without
// a GPU. Attaching is refused, as by the CPU path, until `attaching` is set.
class AttachingBuffers : public compositor::RasterBuffers {
public:
  std::optional<compositor::WindowMemory> attach(base::Channel resource, base::Channel chroma,
                                                 const compositor::GpuLayout &layout,
                                                 std::string &why,
                                                 SystemCallError &error) override {
    if (!attaching || !resource.valid()) {
      error = SystemCallError::kNoCall;
      return std::nullopt;
    }
    premultiplied = layout.premultiplied;
    tenBits = layout.tenBits;
    samples = layout.samples;
    modifier = layout.modifier;
    chromaApart = chroma.valid();
    if (layout.samples) {
      return makeSamples(layout.width, layout.height, *layout.samples, why);
    }
    return make(layout.width, layout.height, layout.premultiplied, why);
  }

  bool attaching = false;
  // Whether the last buffer attached was premultiplied, or had ten bits a component, and what its
  // video samples were, if it held them.
  bool premultiplied = false;
  bool tenBits = false;
  std::optional<compositor::Samples> samples;
  // The last buffer's layout, a DRM format modifier.
  uint64_t modifier = 0;
  // Whether the last buffer of samples had its chroma's memory given apart.
  bool chromaApart = false;
};

// A clip of `items`, as the compositor would hold them.
std::shared_ptr<const compositor::Clip> clipOf(const std::vector<window::ClipboardItem> &items) {
  std::vector<compositor::Clip::Format> formats;
  for (const auto &item : items) {
    formats.push_back({item.format, 0, item.data.size()});
  }
  return compositor::Clip::make(
      std::move(formats),
      [&](uint8_t *into) {
        for (const auto &item : items) {
          std::memcpy(into, item.data.data(), item.data.size());
          into += item.data.size();
        }
        return true;
      },
      nullptr);
}

// The clipboard as the screen holds it, without the history or telling the focused window.
struct TestClipboard : compositor::ClipboardHost {
  std::shared_ptr<const compositor::Clip> held;
  uint64_t generation = 0;
  window::ClipboardKeep keep = window::ClipboardKeep::kHistory;
  uint64_t expires = 0;

  std::shared_ptr<const compositor::Clip> clipboard() const override { return held; }
  uint64_t clipboardGeneration() const override { return generation; }
  base::Async<bool> writeClipboard(uint32_t, std::shared_ptr<const compositor::Clip> clip,
                                   window::ClipboardKeep given, uint64_t expiry) override {
    held = std::move(clip);
    keep = given;
    expires = expiry;
    ++generation;
    co_return true;
  }
  base::Worker &clips() override { return worker; }
  base::AsyncMutex &clipboardTurn() override { return turn; }

  base::Worker worker;
  base::AsyncMutex turn;
  explicit TestClipboard(base::Executor &executor) : worker(executor), turn(executor) {}
};

struct Harness {
  base::Executor executor;
  std::vector<uint32_t> pixels = std::vector<uint32_t>(128 * 96);
  sk_sp<SkSurface> surface = drawing::wrapRaster({pixels.data(), 128, 96, 128 * 4});
  compositor::Scene scene;
  AttachingBuffers buffers;
  TestClipboard clipboard{executor};
  bool clipboardHosted = true;
  // The plain text the clipboard holds, or empty.
  std::string clipboardText() const {
    std::string text;
    if (const auto *format =
            clipboard.held ? clipboard.held->find(window::kClipboardText) : nullptr) {
      (void)clipboard.held->read(*format, text);
    }
    return text;
  }
  bool hold = false;
  unsigned redecorations = 0;
  unsigned commits = 0;
  Signal submitted{executor, false, {}};
  compositor::WindowService service{executor,
                                    scene,
                                    buffers,
                                    [this] {
                                      ++commits;
                                      submitted.set();
                                      if (!hold) {
                                        present();
                                      }
                                    },
                                    1,
                                    "Presentation test",
                                    {},
                                    {},
                                    {},
                                    {},
                                    {},
                                    {},
                                    clipboardHosted ? &clipboard : nullptr,
                                    [this] { ++redecorations; },
                                    {},
                                    {},
                                    [this](SystemCallError &error) { return connect(error); }};
  // Window.connect's channels, served as the compositor serves them.
  std::vector<std::unique_ptr<rpc::Window::Server>> connections;
  desktop::ChannelHandle connect(SystemCallError &) {
    auto pair = base::Channel::create();
    connections.push_back(
        std::make_unique<rpc::Window::Server>(executor, std::move(pair.first), service));
    connections.back()->start();
    return pair.second.release();
  }
  // A surface embedded in the window, served as the compositor serves one.
  std::unique_ptr<compositor::WindowService> embedded;
  std::unique_ptr<rpc::Window::Server> embeddedServer;
  desktop::ChannelHandle embed(uint32_t &surface, SystemCallError &error) {
    if (embedded) {
      error = SystemCallError::kNoMemory;
      return {};
    }
    auto pair = base::Channel::create();
    surface = 2;
    embedded = std::make_unique<compositor::WindowService>(
        executor, scene, buffers,
        [this] {
          if (!hold) {
            present();
          }
        },
        surface, std::string());
    embedded->serveEmbedded();
    embeddedServer =
        std::make_unique<rpc::Window::Server>(executor, std::move(pair.first), *embedded);
    embeddedServer->start();
    scene.embed(1, surface, {});
    return pair.second.release();
  }
  base::ChannelPair rawPair = base::Channel::create();
  base::ChannelPair libraryPair = base::Channel::create();
  rpc::Window::Server rawServer{executor, std::move(rawPair.first), service};
  rpc::Window::Server libraryServer{executor, std::move(libraryPair.first), service};
  base::rpc::Client transport{executor, std::move(rawPair.second), rpc::Window::kInterfaceId};
  rpc::Window::Client raw{transport};
  window::Window window{executor};
  int failures = 0;

  explicit Harness(bool hostClipboard = true) : clipboardHosted(hostClipboard) {
    scene.attach({128, 96, 120});
    scene.place(1, {0, 0, 128, 96}, {0, 0, 128, 96});
    service.reconfigure(40, 30, 120);
    service.allowEmbedding(
        [this](uint32_t &surface, SystemCallError &error) { return embed(surface, error); },
        [this](uint32_t surface, compositor::Rectangle area) {
          scene.embed(1, surface, area);
          if (embedded) {
            embedded->reconfigure(area.width, area.height, 120);
          }
        });
    rawServer.start();
    libraryServer.start();
    transport.start();
  }
  void check(bool condition, const char *message) {
    if (!condition) {
      base::logError("Window presentation: %s", message);
      ++failures;
    }
  }
  void present() {
    (void)scene.composite(*surface->getCanvas());
    ++pass;
    service.carry(0, pass);
    service.presented(0, pass, presentedAt, deadlineAt);
    if (embedded) {
      embedded->carry(0, pass);
      embedded->presented(0, pass, presentedAt, deadlineAt);
    }
  }
  uint64_t pass = 0;
  // When present() says each pass reached the display.
  uint64_t presentedAt = 1000000;
  uint64_t deadlineAt = 0;
  void stop() {
    window.stop();
    transport.stop();
    rawServer.stop();
    libraryServer.stop();
    for (auto &connection : connections) {
      connection->stop();
    }
    if (embeddedServer) {
      embeddedServer->stop();
    }
  }
};

// Window.connect and Window.attach: buffers attached and committed through another channel to the
// window, and released once that channel closes and nothing shows them.
base::Task gpuBufferTests(Harness &test) {
  auto connected = co_await test.raw.connectRequest().send();
  test.check(connected.ok(), "a window gives another channel to itself");
  if (!connected.ok()) {
    test.executor.stop();
    co_return;
  }
  base::rpc::Client transport{test.executor, connected.handles.window.take(),
                              rpc::Window::kInterfaceId};
  rpc::Window::Client other{transport};
  transport.start();

  auto configured = co_await [&] {
    auto request = other.configureRequest();
    request.setSince(UINT32_MAX);
    return request.send();
  }();
  test.check(configured.ok() && configured.results().getWidth() == 40 &&
                 configured.results().getGeneration() == test.service.generation(),
             "another channel reads the window's configuration");

  auto attach = [&](uint32_t stride, ::PixelFormat format = ::PixelFormat::XRGB8888) {
    auto request = other.attachRequest();
    request.handles.resource = base::Channel::create().first;
    request.setWidth(40);
    request.setHeight(30);
    request.setFormat(format);
    request.setStride(stride);
    return request.send();
  };
  auto refused = co_await attach(160);
  test.check(!refused.ok() && refused.status() == SystemCallError::kNoCall,
             "the CPU path attaches no GPU buffer");
  test.buffers.attaching = true;
  auto narrow = co_await attach(100);
  test.check(!narrow.ok() && narrow.status() == SystemCallError::kInvalid,
             "rows narrower than the width are refused");
  auto first = co_await attach(160);
  auto second = co_await attach(160, ::PixelFormat::ARGB8888);
  test.check(first.ok() && second.ok(), "GPU buffers attach through another channel");
  test.check(test.buffers.premultiplied, "an argb8888 GPU buffer attaches premultiplied");
  auto tenBits = co_await attach(160, ::PixelFormat::XRGB2101010);
  test.check(tenBits.ok() && test.buffers.tenBits && !test.buffers.premultiplied,
             "an xrgb2101010 GPU buffer attaches opaque in ten bits");
  if (!first.ok() || !second.ok()) {
    transport.stop();
    test.executor.stop();
    co_return;
  }
  auto shownFirst = first.results().getBuffer();
  auto shownSecond = second.results().getBuffer();

  auto commit = [&](rpc::Window::Client &client, uint32_t buffer) {
    auto request = client.commitRequest();
    request.setBuffer(buffer);
    request.setScale(120);
    request.setGeneration(test.service.generation());
    return request.send();
  };
  auto release = [&](uint32_t buffer) {
    auto request = test.raw.releaseRequest();
    request.setBuffer(buffer);
    return request.send();
  };
  auto committed = co_await commit(other, shownFirst);
  test.check(committed.ok() && committed.results().getReleased().size() == 0,
             "an attached buffer commits through another channel");
  committed = co_await commit(other, shownSecond);
  test.check(committed.ok() && committed.results().getReleased().size() == 1 &&
                 committed.results().getReleased()[0] == shownFirst,
             "replacing an attached buffer releases the one before");

  // A configure left waiting as the channel closes goes with it, so its server can be reaped. Not
  // awaited, so closing resumes nothing; the round trip after it shows it has arrived.
  auto watching = other.configureRequest();
  watching.setSince(test.service.generation());
  (void)watching.send();
  auto current = other.configureRequest();
  current.setSince(UINT32_MAX);
  (void)co_await current.send();
  test.check(!test.connections.back()->idle(), "a configure waits on another channel");

  // Closing the channel releases what it attached, but the buffer shown stays until replaced.
  transport.close();
  test.service.disconnected(&test.connections.back()->transport());
  test.check(test.connections.back()->idle(),
             "a closed channel's wait for a configuration goes with it");
  auto gone = co_await release(shownFirst);
  test.check(!gone.ok() && gone.status() == SystemCallError::kNotFound,
             "a closed channel's unused buffer is released with it");
  auto kept = co_await release(shownSecond);
  test.check(!kept.ok() && kept.status() == SystemCallError::kNotReady,
             "a closed channel's shown buffer stays while shown");

  auto tenBitsRequest = test.raw.acquireRequest();
  tenBitsRequest.setWidth(40);
  tenBitsRequest.setHeight(30);
  tenBitsRequest.setFormat(::PixelFormat::XRGB2101010);
  auto tenBitsAcquired = co_await tenBitsRequest.send();
  test.check(!tenBitsAcquired.ok() && tenBitsAcquired.status() == SystemCallError::kInvalid,
             "the compositor makes no buffer in ten bits");

  auto acquire = test.raw.acquireRequest();
  acquire.setWidth(40);
  acquire.setHeight(30);
  auto acquired = co_await acquire.send();
  test.check(acquired.ok(), "the window's own channel allocates after the other closed");
  if (acquired.ok()) {
    base::Pageset pages{acquired.handles.pages.release()};
    auto replaced = co_await commit(test.raw, acquired.results().getBuffer());
    test.check(replaced.ok() && replaced.results().getReleased().size() == 1 &&
                   replaced.results().getReleased()[0] == shownSecond,
               "replacing a closed channel's buffer reports it released");
    auto swept = co_await release(shownSecond);
    test.check(!swept.ok() && swept.status() == SystemCallError::kNotFound,
               "a closed channel's buffer goes once replaced");
  }
  test.executor.stop();
}

// A commit outstanding as its channel closes no longer holds back the window's other channels: it
// is answered by the pass that carries it, which keeps the buffer it replaced until then. One held
// for its ready fence goes with its channel.
base::Task closedCommitTests(Harness &test) {
  auto acquire = [](rpc::Window::Client &client) {
    auto request = client.acquireRequest();
    request.setWidth(40);
    request.setHeight(30);
    return request.send();
  };
  auto commit = [&test](rpc::Window::Client &client, uint32_t buffer) {
    auto request = client.commitRequest();
    request.setBuffer(buffer);
    request.setScale(120);
    request.setGeneration(test.service.generation());
    return request.send();
  };
  auto fenced = [&test](rpc::Window::Client &client, uint32_t buffer, base::Event ready) {
    auto request = client.commitRequest();
    request.setBuffer(buffer);
    request.setScale(120);
    request.setGeneration(test.service.generation());
    request.handles.ready = std::move(ready);
    return request.send();
  };
  auto release = [&test](uint32_t buffer) {
    auto request = test.raw.releaseRequest();
    request.setBuffer(buffer);
    return request.send();
  };
  // A call answered at once, after which the channel's earlier calls have been handled.
  auto roundTrip = [](rpc::Window::Client &client) {
    auto request = client.configureRequest();
    request.setSince(UINT32_MAX);
    return request.send();
  };

  auto first = co_await acquire(test.raw);
  test.check(first.ok(), "the window's own channel allocates");
  if (!first.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset firstPages{first.handles.pages.release()};
  auto shownFirst = first.results().getBuffer();
  test.check((co_await commit(test.raw, shownFirst)).ok(), "the window's own channel commits");

  // Shown, but left unanswered as no pass comes, when its channel closes. Not awaited, so closing
  // resumes nothing.
  auto connected = co_await test.raw.connectRequest().send();
  test.check(connected.ok(), "a window gives another channel to itself");
  if (!connected.ok()) {
    test.executor.stop();
    co_return;
  }
  base::rpc::Client transport{test.executor, connected.handles.window.take(),
                              rpc::Window::kInterfaceId};
  rpc::Window::Client other{transport};
  transport.start();
  auto theirs = co_await acquire(other);
  test.check(theirs.ok(), "another channel allocates");
  if (!theirs.ok()) {
    transport.stop();
    test.executor.stop();
    co_return;
  }
  base::Pageset theirPages{theirs.handles.pages.release()};
  auto theirBuffer = theirs.results().getBuffer();
  test.hold = true;
  (void)commit(other, theirBuffer);
  (void)co_await roundTrip(other);
  transport.close();
  test.service.disconnected(&test.connections.back()->transport());
  auto protectedFirst = co_await release(shownFirst);
  test.check(!protectedFirst.ok() && protectedFirst.status() == SystemCallError::kNotReady,
             "a closed channel's unanswered commit keeps the buffer it replaced");

  test.hold = false;
  auto second = co_await acquire(test.raw);
  test.check(second.ok(), "the window's own channel allocates again");
  if (!second.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset secondPages{second.handles.pages.release()};
  auto secondBuffer = second.results().getBuffer();
  auto replaced = co_await commit(test.raw, secondBuffer);
  test.check(replaced.ok(), "a closed channel's unanswered commit holds back no other channel's");
  test.check(replaced.ok() && replaced.results().getReleased().size() == 1 &&
                 replaced.results().getReleased()[0] == theirBuffer,
             "the next commit replaces the closed channel's buffer");
  test.check((co_await release(shownFirst)).ok(),
             "the buffer a closed channel's commit replaced goes once a pass answers it");
  auto theirsGone = co_await release(theirBuffer);
  test.check(!theirsGone.ok() && theirsGone.status() == SystemCallError::kNotFound,
             "a closed channel's buffer goes once replaced and answered");

  // Held for a fence no one will set when its channel closes.
  auto again = co_await test.raw.connectRequest().send();
  test.check(again.ok(), "a window gives a third channel to itself");
  if (!again.ok()) {
    test.executor.stop();
    co_return;
  }
  base::rpc::Client heldTransport{test.executor, again.handles.window.take(),
                                  rpc::Window::kInterfaceId};
  rpc::Window::Client heldClient{heldTransport};
  heldTransport.start();
  auto drawing = co_await acquire(heldClient);
  test.check(drawing.ok(), "the third channel allocates");
  if (!drawing.ok()) {
    heldTransport.stop();
    test.executor.stop();
    co_return;
  }
  base::Pageset drawingPages{drawing.handles.pages.release()};
  auto drawingBuffer = drawing.results().getBuffer();
  auto ready = base::EventRef::create();
  (void)fenced(heldClient, drawingBuffer, std::move(ready.second));
  (void)co_await roundTrip(heldClient);
  auto commits = test.commits;
  heldTransport.close();
  test.service.disconnected(&test.connections.back()->transport());

  auto third = co_await acquire(test.raw);
  test.check(third.ok(), "the window's own channel allocates a third time");
  if (!third.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset thirdPages{third.handles.pages.release()};
  auto afterHeld = co_await commit(test.raw, third.results().getBuffer());
  test.check(afterHeld.ok() && test.commits == commits + 1,
             "a closed channel's commit held for its fence goes with it, never shown");
  test.check(afterHeld.ok() && afterHeld.results().getReleased().size() == 1 &&
                 afterHeld.results().getReleased()[0] == secondBuffer,
             "the next commit replaces what was shown before the held one");
  auto drawingGone = co_await release(drawingBuffer);
  test.check(!drawingGone.ok() && drawingGone.status() == SystemCallError::kNotFound,
             "a closed channel's held buffer goes with it");
  test.executor.stop();
}

// Window.embed and Window.placeEmbedded: a surface another client draws into, which configures as
// its area's pixels, takes buffers of any size at any generation, and shows beneath the window's
// translucent buffer, scaled to fill the area, once the window's commit places it.
base::Task embeddedTests(Harness &test) {
  auto commitOwner = [&](uint32_t buffer, std::optional<window::Rectangle> damage = {},
                         bool opaqueAround = false) {
    auto request = test.raw.commitRequest();
    request.setBuffer(buffer);
    request.setScale(120);
    request.setGeneration(test.service.generation());
    request.setOpaqueAround(opaqueAround);
    if (damage) {
      auto list = request.initDamage(1);
      list[0].setX(static_cast<uint32_t>(damage->x));
      list[0].setY(static_cast<uint32_t>(damage->y));
      list[0].setWidth(damage->width);
      list[0].setHeight(damage->height);
    }
    return request.send();
  };
  // Its pages start transparent, so the surface shows wherever the window draws nothing.
  auto ownerRequest = test.raw.acquireRequest();
  ownerRequest.setWidth(40);
  ownerRequest.setHeight(30);
  ownerRequest.setFormat(::PixelFormat::ARGB8888);
  auto owner = co_await ownerRequest.send();
  auto embedded = co_await test.raw.embedRequest().send();
  test.check(owner.ok() && embedded.ok(), "a window embeds a surface");
  if (!owner.ok() || !embedded.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset ownerPages{owner.handles.pages.release()};
  auto surface = embedded.results().getSurface();
  base::rpc::Client transport{test.executor, embedded.handles.channel.take(),
                              rpc::Window::kInterfaceId};
  rpc::Window::Client client{transport};
  transport.start();

  auto again = co_await test.raw.embedRequest().send();
  test.check(!again.ok() && again.status() == SystemCallError::kNoMemory,
             "a window embeds no more surfaces than it may");
  auto unknown = [&] {
    auto request = test.raw.placeEmbeddedRequest();
    request.setSurface(surface + 7);
    request.setWidth(4);
    request.setHeight(4);
    return request.send();
  }();
  auto refused = co_await unknown;
  test.check(!refused.ok() && refused.status() == SystemCallError::kNotFound,
             "a window places only the surfaces it embedded");
  auto title = client.setTitleRequest();
  title.setTitle("Embedded");
  auto titled = co_await title.send();
  auto nested = co_await client.embedRequest().send();
  test.check(!titled.ok() && titled.status() == SystemCallError::kNoCall && !nested.ok() &&
                 nested.status() == SystemCallError::kNoCall,
             "an embedded surface takes only the calls that draw it");

  auto configure = [&](uint32_t since) {
    auto request = client.configureRequest();
    request.setSince(since);
    return request.send();
  };
  auto first = co_await configure(0);
  test.check(first.ok() && first.results().getWidth() == 0 && first.results().getScale() == 120,
             "an embedded surface not yet placed has no area");

  // Placed with the window's next commit, it configures as its area's pixels.
  auto place = test.raw.placeEmbeddedRequest();
  place.setSurface(surface);
  place.setX(10);
  place.setY(5);
  place.setWidth(20);
  place.setHeight(10);
  test.check((co_await place.send()).ok(), "a window places its surface");
  auto placed = co_await commitOwner(owner.results().getBuffer());
  auto reconfigured = co_await configure(first.ok() ? first.results().getGeneration() : 0);
  test.check(placed.ok() && reconfigured.ok() && reconfigured.results().getWidth() == 20 &&
                 reconfigured.results().getHeight() == 10,
             "a placed surface configures as its area's pixels");

  // A buffer of another size, committed at any generation, fills the area.
  auto bufferRequest = client.acquireRequest();
  bufferRequest.setWidth(4);
  bufferRequest.setHeight(2);
  auto buffer = co_await bufferRequest.send();
  test.check(buffer.ok(), "an embedded surface allocates");
  if (buffer.ok()) {
    base::Pageset pages{buffer.handles.pages.release()};
    auto stride = buffer.results().getStride();
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, stride * 2);
    auto *pixels =
        reinterpret_cast<uint8_t *>(mapping.map(pages, stride * 2, MemoryPermissions::kReadWrite,
                                                MemoryCache::kWriteBack, 0, mapping.start()));
    for (uint32_t y = 0; y < 2; ++y) {
      auto *row = reinterpret_cast<uint32_t *>(pixels + y * stride);
      std::fill(row, row + 4, 0xff00ff00);
    }
    auto request = client.commitRequest();
    request.setBuffer(buffer.results().getBuffer());
    request.setScale(120);
    request.setGeneration(12345);
    auto committed = co_await request.send();
    test.check(committed.ok(), "an embedded surface commits at any generation");
    // The window's 40 by 30 buffer fills the 128 by 96 screen, so the area (10, 5, 20, 10) is
    // (32, 16) to (96, 48) there.
    auto at = [&](uint32_t x, uint32_t y) { return test.pixels[y * 128 + x] & 0xffffff; };
    test.check(at(32, 16) == 0x00ff00 && at(95, 47) == 0x00ff00,
               "an embedded surface fills its area, scaled");
    test.check(at(31, 16) != 0x00ff00 && at(96, 47) != 0x00ff00 && at(32, 48) != 0x00ff00,
               "and only its area");

    // What the window draws over it hides it there: an opaque pixel at (10, 5), (32, 16) to
    // (35, 19) on the screen.
    auto ownerStride = owner.results().getStride();
    auto ownerMapping = base::Vmar::reserve(kCurrentAddressSpace, ownerStride * 30);
    auto *ownerPixels = reinterpret_cast<uint8_t *>(
        ownerMapping.map(ownerPages, ownerStride * 30, MemoryPermissions::kReadWrite,
                         MemoryCache::kWriteBack, 0, ownerMapping.start()));
    reinterpret_cast<uint32_t *>(ownerPixels + 5 * ownerStride)[10] = 0xffff0000;
    (void)co_await commitOwner(owner.results().getBuffer(), window::Rectangle{10, 5, 1, 1});
    test.check(at(32, 16) == 0xff0000 && at(36, 16) == 0x00ff00,
               "the window's opaque pixels are drawn over an embedded surface");

    // Said to be opaque around its surface, its transparent pixels there are drawn as opaque black,
    // and only the surface shows through.
    auto beneath = at(8, 8);
    (void)co_await commitOwner(owner.results().getBuffer(), window::Rectangle{0, 0, 40, 30}, true);
    test.check(beneath != 0 && at(8, 8) == 0 && at(31, 16) == 0 && at(36, 16) == 0x00ff00,
               "a window opaque around its surfaces hides what is below it there");
    (void)co_await commitOwner(owner.results().getBuffer(), window::Rectangle{0, 0, 40, 30});

    // Taken off with the window's next commit, the window shows again.
    auto off = test.raw.placeEmbeddedRequest();
    off.setSurface(surface);
    (void)co_await off.send();
    (void)co_await commitOwner(owner.results().getBuffer());
    test.check(at(40, 20) != 0x00ff00, "a surface taken off shows nothing");
  }
  transport.stop();
  test.executor.stop();
}

// Window::attachSamples: GPU memory holding video samples, attached to a surface embedded in a
// window, which holds more attached buffers than it acquires, committed and released as the window
// library gives them.
base::Task attachedSampleTests(Harness &test) {
  auto ownerRequest = test.raw.acquireRequest();
  ownerRequest.setWidth(40);
  ownerRequest.setHeight(30);
  auto owner = co_await ownerRequest.send();
  auto embedded = co_await test.raw.embedRequest().send();
  if (!owner.ok() || !embedded.ok()) {
    test.check(false, "a window embeds a surface for samples");
    test.executor.stop();
    co_return;
  }
  base::Pageset ownerPages{owner.handles.pages.release()};
  auto place = test.raw.placeEmbeddedRequest();
  place.setSurface(embedded.results().getSurface());
  place.setWidth(20);
  place.setHeight(10);
  (void)co_await place.send();
  auto commitOwner = test.raw.commitRequest();
  commitOwner.setBuffer(owner.results().getBuffer());
  commitOwner.setScale(120);
  commitOwner.setGeneration(test.service.generation());
  (void)co_await commitOwner.send();

  window::Window surface{test.executor};
  auto attached = co_await surface.attach(embedded.handles.channel.take());
  test.check(attached, "the window library attaches to an embedded surface");

  // Any channel stands for a GPU resource to the stand-in, which attaches what it is given.
  int descriptor = -1;
  const auto *files = base::fileOperations();
  if (!attached || !files || !files->wrapHandle ||
      files->wrapHandle(base::Channel::create().first.release(), HandleRights(ChannelRights::kAll),
                        &descriptor)) {
    test.check(false, "a descriptor stands for a channel");
    surface.close();
    test.executor.stop();
    co_return;
  }
  window::GpuSamples layout{64, 32, 0, 64, 64 * 32, 64, {}};
  auto error = SystemCallError::kSuccess;
  auto refused = co_await surface.attachSamples(descriptor, layout, &error);
  test.check(refused == 0 && error == SystemCallError::kNoCall,
             "the CPU path attaches no GPU memory of samples");
  test.buffers.attaching = true;
  auto narrow = layout;
  narrow.chromaStride = 63;
  auto narrowed = co_await surface.attachSamples(descriptor, narrow, &error);
  test.check(narrowed == 0 && error == SystemCallError::kInvalid,
             "chroma rows narrower than the samples are refused");

  // More than the four buffers a surface acquires, as a decoder keeps pictures in.
  std::vector<uint32_t> buffers;
  for (int index = 0; index < 6; ++index) {
    buffers.push_back(co_await surface.attachSamples(descriptor, layout));
  }
  test.check(std::ranges::none_of(buffers, [](uint32_t each) { return each == 0; }),
             "a surface attaches more buffers of samples than it acquires");
  test.check(test.buffers.samples && test.buffers.samples->matrix == 1 &&
                 !test.buffers.samples->fullRange && !test.buffers.samples->tenBits,
             "samples attach as BT.709 in eight bits by default");
  auto deep = layout;
  deep.stride = 128;
  deep.chromaStride = 128;
  deep.samples = {window::Samples::Matrix::kBt2020, true, true};
  auto deepBuffer = co_await surface.attachSamples(descriptor, deep);
  test.check(deepBuffer != 0 && test.buffers.samples && test.buffers.samples->matrix == 2 &&
                 test.buffers.samples->fullRange && test.buffers.samples->tenBits,
             "samples attach in ten bits as their matrix and range say");
  test.check(!test.buffers.chromaApart, "chroma given with the luma comes with it");
  test.check(test.buffers.modifier == 0, "samples attach as linear by default");
  // Intel's compressed Tile4, I915_FORMAT_MOD_4_TILED_LNL_CCS, as its GPU decodes into.
  auto tiled = layout;
  tiled.modifier = (uint64_t{1} << 56) | 16;
  auto tiledBuffer = co_await surface.attachSamples(descriptor, tiled);
  test.check(tiledBuffer != 0 && test.buffers.modifier == tiled.modifier,
             "samples attach in the layout given");
  auto apart = layout;
  if (!files->wrapHandle(base::Channel::create().first.release(), HandleRights(ChannelRights::kAll),
                         &apart.chromaMemory)) {
    auto apartBuffer = co_await surface.attachSamples(descriptor, apart);
    test.check(apartBuffer != 0 && test.buffers.chromaApart,
               "chroma given in memory of its own comes apart");
    ::close(apart.chromaMemory);
  }
  ::close(descriptor);

  window::Rectangle all{0, 0, 64, 32};
  auto shown = co_await surface.commit(buffers[0], &all, 1);
  test.check(shown == window::CommitResult::kPresented && surface.released().empty(),
             "an attached buffer of samples commits");
  shown = co_await surface.commit(buffers[1], &all, 1);
  auto released = surface.released();
  test.check(shown == window::CommitResult::kPresented && released.size() == 1 &&
                 released[0] == buffers[0],
             "replacing an attached buffer releases the one before");
  test.check(!(co_await surface.release(buffers[1])) && (co_await surface.release(buffers[0])),
             "an attached buffer is disposed of once it is not shown");
  surface.close();
  test.executor.stop();
}

base::Task rawTests(Harness &test) {
  auto acquire = test.raw.acquireRequest();
  acquire.setWidth(40);
  acquire.setHeight(30);
  auto acquired = co_await acquire.send();
  test.check(acquired.ok(), "raw allocation");
  if (!acquired.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset pages{acquired.handles.pages.release()};
  auto id = acquired.results().getBuffer();
  auto show = [&](uint32_t generation) {
    auto request = test.raw.commitRequest();
    request.setBuffer(id);
    request.setScale(120);
    request.setGeneration(generation);
    return request.send();
  };
  test.hold = true;
  auto pending = show(1);
  co_await test.submitted;
  test.check(!pending.await_ready(), "commit must wait for presentation");
  auto overlap = co_await show(1);
  test.check(!overlap.ok() && overlap.status() == SystemCallError::kNotReady,
             "overlapping commit must be rejected");
  auto release = test.raw.releaseRequest();
  release.setBuffer(id);
  auto protectedBuffer = co_await release.send();
  test.check(!protectedBuffer.ok() && protectedBuffer.status() == SystemCallError::kNotReady,
             "pending/displayed buffer must remain allocated");
  test.present();
  auto presented = co_await pending;
  test.check(presented.ok() && presented.results().getReleased().size() == 0,
             "first presentation releases nothing");

  auto secondRequest = test.raw.acquireRequest();
  secondRequest.setWidth(40);
  secondRequest.setHeight(30);
  auto second = co_await secondRequest.send();
  test.check(second.ok(), "second raw allocation");
  if (!second.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset secondPages{second.handles.pages.release()};
  auto original = id;
  id = second.results().getBuffer();
  auto stale = co_await show(0);
  test.check(!stale.ok() && stale.status() == SystemCallError::kInvalid,
             "stale generation must be rejected");
  auto replacing = show(1);
  co_await test.submitted;
  auto earlyRelease = test.raw.releaseRequest();
  earlyRelease.setBuffer(original);
  auto stillHeld = co_await earlyRelease.send();
  test.check(!stillHeld.ok() && stillHeld.status() == SystemCallError::kNotReady,
             "replaced buffer stays protected until presentation completes");
  test.present();
  auto replacement = co_await replacing;
  test.check(replacement.ok() && replacement.results().getReleased().size() == 1 &&
                 replacement.results().getReleased()[0] == original,
             "stale commit must not replace scene ownership");
  auto retired = test.raw.releaseRequest();
  retired.setBuffer(original);
  test.check((co_await retired.send()).ok(), "replaced buffer can be disposed");

  auto thirdRequest = test.raw.acquireRequest();
  thirdRequest.setWidth(40);
  thirdRequest.setHeight(30);
  auto third = co_await thirdRequest.send();
  test.check(third.ok(), "third raw allocation");
  if (!third.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset thirdPages{third.handles.pages.release()};
  auto drawn = third.results().getBuffer();
  auto fenced = [&](uint32_t buffer, base::Event ready) {
    auto request = test.raw.commitRequest();
    request.setBuffer(buffer);
    request.setScale(120);
    request.setGeneration(1);
    request.handles.ready = std::move(ready);
    return request.send();
  };
  auto dispose = [&](uint32_t buffer) {
    auto request = test.raw.releaseRequest();
    request.setBuffer(buffer);
    return request.send();
  };

  // A commit with a ready fence is held, scene untouched, until its producer signals.
  auto commits = test.commits;
  auto ready = base::EventRef::create();
  auto held = fenced(drawn, std::move(ready.second));
  auto heldRelease = co_await dispose(drawn);
  test.check(!heldRelease.ok() && heldRelease.status() == SystemCallError::kNotReady,
             "a buffer waiting for its fence stays allocated");
  test.check(test.commits == commits && !held.await_ready(),
             "a commit waits for its fence before it is shown");
  auto heldOverlap = co_await show(1);
  test.check(!heldOverlap.ok() && heldOverlap.status() == SystemCallError::kNotReady,
             "a commit waiting for its fence is outstanding");
  ready.first.signalPeer(0, window::kFrameReady);
  co_await test.submitted;
  test.present();
  auto shown = co_await held;
  test.check(shown.ok() && shown.results().getReleased().size() == 1 &&
                 shown.results().getReleased()[0] == id,
             "a ready fence shows its commit");

  // A producer that goes away without signalling fails the commit and changes nothing.
  auto abandoned = base::EventRef::create();
  auto dropped = fenced(id, std::move(abandoned.second));
  abandoned.first.reset();
  auto failed = co_await dropped;
  test.check(!failed.ok() && failed.status() == SystemCallError::kPeerClosed,
             "an abandoned fence fails its commit");
  auto stillShown = co_await dispose(drawn);
  test.check(!stillShown.ok() && stillShown.status() == SystemCallError::kNotReady,
             "an abandoned fence leaves the shown buffer");
  test.check((co_await dispose(id)).ok(), "an abandoned commit's buffer can be disposed");

  // Answered once its pass is drawn, before the frame reaches the display, as the GPU path answers
  // where nothing reads the buffer it replaced: that buffer comes back then, and the input the
  // commit carried is measured only once the frame is shown.
  auto lastRequest = test.raw.acquireRequest();
  lastRequest.setWidth(40);
  lastRequest.setHeight(30);
  auto last = co_await lastRequest.send();
  test.check(last.ok(), "fourth raw allocation");
  if (!last.ok()) {
    test.executor.stop();
    co_return;
  }
  base::Pageset lastPages{last.handles.pages.release()};
  auto early = [&] {
    auto request = test.raw.commitRequest();
    request.setBuffer(last.results().getBuffer());
    request.setScale(120);
    request.setGeneration(1);
    request.setInput(500000);
    return request.send();
  }();
  co_await test.submitted;
  ++test.pass;
  test.service.carry(0, test.pass);
  // Another output's passes answer none of what this one's carried.
  test.service.composed(1, test.pass, 900000);
  test.service.composed(0, test.pass, 920000);
  auto answered = co_await early;
  test.check(answered.ok() && answered.results().getReleased().size() == 1 &&
                 answered.results().getReleased()[0] == drawn &&
                 answered.results().getDeadline() == 920000,
             "a commit answered once its pass is drawn releases the buffer it replaced");
  test.check(test.service.measured() == 0, "its input waits for the frame to be shown");
  test.service.presented(0, test.pass, 950000);
  test.check(test.service.measured() == 500000, "its input is measured once the frame is shown");
  test.check((co_await dispose(drawn)).ok(), "a buffer answered before its frame is shown can be "
                                             "disposed");
  test.executor.stop();
}

// A window's configuration carries its output's refresh rates, and the window can ask when the
// output last refreshed; a commit's answer says when the commit before it reached the screen; and
// a commit asking for a time waits for it. See services/windows.md, Showing a frame at a time.
base::Task timingTests(Harness &test) {
  auto stop = [&] { test.executor.stop(); };
  std::vector<base::Pageset> pages;
  std::vector<uint32_t> buffers;
  for (int index = 0; index < 2; ++index) {
    auto request = test.raw.acquireRequest();
    request.setWidth(40);
    request.setHeight(30);
    auto acquired = co_await request.send();
    test.check(acquired.ok(), "a buffer to commit at times");
    if (!acquired.ok()) {
      stop();
      co_return;
    }
    pages.emplace_back(acquired.handles.pages.release());
    buffers.push_back(acquired.results().getBuffer());
  }
  struct Timing {
    uint64_t target = 0;
    bool relative = false;
    bool nearest = false;
  };
  auto commit = [&](uint32_t buffer, Timing timing = {}) {
    auto request = test.raw.commitRequest();
    request.setBuffer(buffer);
    request.setScale(120);
    request.setGeneration(test.service.generation());
    request.setTarget(timing.target);
    request.setRelative(timing.relative);
    request.setNearest(timing.nearest);
    return request.send();
  };
  // A round trip, after which a commit sent before it has been taken.
  auto configure = [&] {
    auto request = test.raw.configureRequest();
    request.setSince(UINT32_MAX);
    return request.send();
  };
  auto now = [] {
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return static_cast<uint64_t>(time.tv_sec) * 1'000'000 +
           static_cast<uint64_t>(time.tv_nsec) / 1'000;
  };

  test.presentedAt = 1'000'000;
  auto first = co_await commit(buffers[0]);
  test.check(first.ok() && first.results().getShown() == 0,
             "a window's first commit follows nothing shown");
  test.presentedAt = 1'100'000;
  auto second = co_await commit(buffers[1]);
  test.check(second.ok() && second.results().getShown() == 1'000'000,
             "a commit's answer says when the one before it reached the screen");

  auto generation = test.service.generation();
  auto commits = test.commits;
  compositor::WindowService::Composition composition;
  composition.refreshMillihertz = 120'000;
  composition.slowestRefreshMillihertz = 48'000;
  test.service.compose(composition);
  auto configured = co_await configure();
  test.check(configured.ok() && configured.results().getRefreshMillihertz() == 120'000 &&
                 configured.results().getSlowestRefreshMillihertz() == 48'000,
             "a window's configuration carries its output's refresh rates");
  test.check(test.service.generation() != generation && test.commits == commits,
             "another refresh rate is a new configuration, and redraws nothing");

  // When the window's output last refreshed, as the compositor knows it, with its rate.
  auto unknown = co_await test.raw.refreshedRequest().send();
  test.check(unknown.ok() && unknown.results().getRefresh() == 0 &&
                 unknown.results().getRefreshMillihertz() == 120'000,
             "a window's output has refreshed at no known time until the compositor says");
  test.service.setRefreshed([] { return uint64_t{1'150'000}; });
  auto refreshed = co_await test.raw.refreshedRequest().send();
  test.check(refreshed.ok() && refreshed.results().getRefresh() == 1'150'000 &&
                 refreshed.results().getRefreshMillihertz() == 120'000,
             "a window learns when its output last refreshed, and at what rate");

  // Answered once its pass is drawn, before its frame is shown: the commit after it learns when.
  test.hold = true;
  auto early = commit(buffers[0]);
  test.submitted.signaled = false;
  co_await test.submitted;
  ++test.pass;
  test.service.carry(0, test.pass);
  test.service.composed(0, test.pass);
  auto answered = co_await early;
  test.check(answered.ok() && answered.results().getShown() == 1'100'000,
             "a commit answered before its frame is shown says when the one before was");
  test.service.presented(0, test.pass, 1'200'000);
  test.hold = false;
  test.presentedAt = 0;
  auto after = co_await commit(buffers[1]);
  test.check(after.ok() && after.results().getShown() == 1'200'000,
             "and the commit after it when it was");
  test.presentedAt = 1'300'000;
  auto hidden = co_await commit(buffers[0]);
  test.check(hidden.ok() && hidden.results().getShown() == 0,
             "a commit after one not shown is told none was");

  unsigned timed = 0;
  test.service.setTimed([&timed] { ++timed; });

  // A commit for a time waits, outstanding, until it is released.
  commits = test.commits;
  auto target = now() + 500'000;
  auto waiting = commit(buffers[1], {target, false, true});
  (void)co_await configure();
  auto due = test.service.due();
  test.check(timed == 1 && due && due->target == target && due->nearest,
             "a commit for a time says when it is due");
  test.check(test.commits == commits && !waiting.await_ready(),
             "a commit for a time is not shown before it is released");
  auto overlap = co_await commit(buffers[0]);
  test.check(!overlap.ok() && overlap.status() == SystemCallError::kNotReady,
             "a commit for a time is outstanding");
  auto keep = test.raw.releaseRequest();
  keep.setBuffer(buffers[1]);
  auto kept = co_await keep.send();
  test.check(!kept.ok() && kept.status() == SystemCallError::kNotReady,
             "a buffer waiting for its time stays");
  test.presentedAt = 2'000'000;
  test.service.release();
  auto released = co_await waiting;
  test.check(released.ok() && released.results().getReleased().size() == 1 &&
                 released.results().getReleased()[0] == buffers[0] && !test.service.due(),
             "a released commit is shown");

  auto far = commit(buffers[0], {now() + 10'000'000});
  (void)co_await configure();
  due = test.service.due();
  test.check(due && due->target <= now() + 1'000'000 && !due->nearest,
             "a time more than a second away is a second away");
  test.presentedAt = 2'100'000;
  test.service.release();
  (void)co_await far;

  auto counted = commit(buffers[1], {20'000, true});
  (void)co_await configure();
  due = test.service.due();
  test.check(due && due->target == 2'120'000,
             "a relative time counts from when the commit before was shown");
  test.service.release();
  (void)co_await counted;

  // One after a commit not yet shown waits to learn when it was.
  test.hold = true;
  auto unshown = commit(buffers[0]);
  test.submitted.signaled = false;
  co_await test.submitted;
  ++test.pass;
  test.service.carry(0, test.pass);
  test.service.composed(0, test.pass);
  (void)co_await unshown;
  timed = 0;
  auto learning = commit(buffers[1], {30'000, true});
  (void)co_await configure();
  test.check(!test.service.due() && timed == 0,
             "a relative time waits for the commit before to be shown");
  test.service.presented(0, test.pass, 2'500'000);
  due = test.service.due();
  test.check(timed == 1 && due && due->target == 2'530'000, "and then counts from when it was");
  test.hold = false;
  test.presentedAt = 0;
  test.service.release();
  (void)co_await learning;

  auto before = now();
  auto fromNow = commit(buffers[0], {40'000, true});
  (void)co_await configure();
  due = test.service.due();
  test.check(due && due->target >= before + 40'000 && due->target <= now() + 40'000,
             "after a commit not shown, a relative time counts from the commit");
  test.service.release();
  (void)co_await fromNow;

  // Its ready fence and its time are both waited for, in either order.
  auto fenced = [&](uint32_t buffer, base::Event ready) {
    auto request = test.raw.commitRequest();
    request.setBuffer(buffer);
    request.setScale(120);
    request.setGeneration(test.service.generation());
    request.setTarget(now() + 300'000);
    request.handles.ready = std::move(ready);
    return request.send();
  };
  commits = test.commits;
  auto ready = base::EventRef::create();
  auto timeFirst = fenced(buffers[1], std::move(ready.second));
  (void)co_await configure();
  test.service.release();
  test.check(test.commits == commits && !timeFirst.await_ready(),
             "a commit whose time has come waits for its fence");
  test.submitted.signaled = false;
  ready.first.signalPeer(0, window::kFrameReady);
  co_await test.submitted;
  test.check((co_await timeFirst).ok(), "and is shown once its fence is ready");

  commits = test.commits;
  auto drawn = base::EventRef::create();
  auto fenceFirst = fenced(buffers[0], std::move(drawn.second));
  drawn.first.signalPeer(0, window::kFrameReady);
  (void)co_await configure();
  test.check(test.commits == commits && test.service.due() && !fenceFirst.await_ready(),
             "a commit whose fence is ready waits for its time");
  test.service.release();
  test.check((co_await fenceFirst).ok(), "and is shown once it is released");
  stop();
}

void paint(window::Frame &frame, uint32_t color) {
  auto surface = frame.surface();
  for (uint32_t y = 0; y < surface.height; ++y) {
    for (uint32_t x = 0; x < surface.width; ++x) {
      surface.rowAt(y)[x] = color;
    }
  }
}

bool painted(const window::Frame &frame, uint32_t color) {
  auto surface = frame.surface();
  for (uint32_t y = 0; y < surface.height; ++y) {
    for (uint32_t x = 0; x < surface.width; ++x) {
      if (surface.rowAt(y)[x] != color) {
        return false;
      }
    }
  }
  return surface.valid();
}

// Acquires a frame, fills it with `color` and presents it, returning its age.
base::Async<uint32_t> presentColor(Harness &test, uint32_t color) {
  auto frame = co_await test.window.acquire();
  test.check(frame.valid(), "acquire a frame to present");
  auto age = frame.age();
  paint(frame, color);
  auto surface = frame.surface();
  window::Rectangle full{0, 0, surface.width, surface.height};
  test.check(co_await test.window.commit(std::move(frame), &full, 1) ==
                 window::CommitResult::kPresented,
             "present a filled frame");
  co_return age;
}

// An event's input time reaches the window, the window's next frame carries it back, and the frame
// that shows it is measured once; a frame not shown is not. See library/trace.md#input-to-photon.
base::Task inputTimeTests(Harness &test) {
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach window for input times");
  if (!test.window.valid()) {
    test.executor.stop();
    co_return;
  }

  compositor::Event key;
  key.kind = compositor::Input::kKey;
  key.time = 400000;
  test.service.post(key);
  std::vector<window::Event> events;
  test.check(co_await test.window.input(events) && (events.size() == 1) &&
                 (events.front().time == 400000),
             "an event's input time reaches the window");

  // Not shown: nothing is measured.
  test.presentedAt = 0;
  (void)co_await presentColor(test, 0x404040);
  test.check(test.service.measured() == 0, "a frame that was not shown measures nothing");

  test.presentedAt = 900000;
  test.deadlineAt = 910000;
  (void)co_await presentColor(test, 0x505050);
  test.check(test.service.measured() == 400000, "the frame after an input is measured showing it");
  test.check(test.window.deadline() == 910000, "a commit's answer says when the next is due");
  test.deadlineAt = 0;

  // The next frame carries the same input, which was measured already.
  key.time = 950000;
  test.service.post(key);
  (void)co_await test.window.input(events);
  test.presentedAt = 940000;
  (void)co_await presentColor(test, 0x606060);
  test.check(test.service.measured() == 400000, "an input newer than its frame is not measured");
  test.executor.stop();
}

base::Task ageTests(Harness &test) {
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach window for buffer ages");
  if (!test.window.valid()) {
    test.executor.stop();
    co_return;
  }
  test.check(co_await presentColor(test, 0x101010) == 0 &&
                 co_await presentColor(test, 0x202020) == 0,
             "new buffers have no age");

  // Two buffers alternate, so each one acquired holds the image of two commits ago.
  auto frame = co_await test.window.acquire();
  test.check(frame.age() == 2 && painted(frame, 0x101010),
             "a reused buffer holds the image of its age");
  auto pixels = frame.surface().pixels;
  paint(frame, 0x303030);
  frame = {};
  test.check(frame.age() == 0, "an invalid frame has no age");
  frame = co_await test.window.acquire();
  test.check(frame.surface().pixels == pixels && frame.age() == 0,
             "a dropped lease leaves its buffer with no age");
  paint(frame, 0x303030);
  test.check(co_await test.window.commit(std::move(frame), nullptr, 0) ==
                 window::CommitResult::kPresented,
             "present over a dropped lease");
  frame = co_await test.window.acquire();
  test.check(frame.age() == 2 && painted(frame, 0x202020),
             "the other buffer keeps its age across a dropped lease");
  test.check(co_await test.window.commit(std::move(frame), nullptr, 0) ==
                 window::CommitResult::kPresented,
             "present a frame unchanged");
  test.check(co_await presentColor(test, 0x404040) == 2, "the redrawn buffer has an age again");

  // The same pixel size in a new configuration keeps both buffers, with contents drawn for the old.
  test.service.reconfigure(20, 15, 240);
  test.check(co_await test.window.reconfigured(), "watch a same-size configuration change");
  frame = co_await test.window.acquire();
  test.check(frame.valid() && frame.surface().width == 40 && painted(frame, 0x202020) &&
                 frame.age() == 0,
             "a buffer presented for another configuration has no age");
  frame = {};
  test.check(co_await presentColor(test, 0x505050) == 0 &&
                 co_await presentColor(test, 0x606060) == 0 &&
                 co_await presentColor(test, 0x707070) == 2,
             "buffers presented in the new configuration age again");
  test.executor.stop();
}

base::Task titleTests(Harness &test) {
  test.check(!co_await test.window.setTitle("closed"), "closed window refuses title changes");
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach title channel");
  auto generation = test.service.generation();
  test.hold = true;
  std::string sliced = "remote \xc3\xa9 trailing";
  test.check(co_await test.window.setTitle(std::string_view(sliced).substr(0, 9)) &&
                 test.service.title() == "remote \xc3\xa9" && test.redecorations == 1,
             "title update copies sliced UTF-8 text and redecorates before replying");
  test.check(test.submitted.signaled && test.pass == 0 && test.service.generation() == generation,
             "title schedules drawing without waiting for presentation or reconfiguring");
  test.check(co_await test.window.setTitle("remote \xc3\xa9") && test.redecorations == 1,
             "unchanged title does not redecorate");
  test.check(co_await test.window.setTitle("") && test.service.title().empty(),
             "empty title clears the caption");
  std::string largest(window::kMaximumTitleBytes, 't');
  test.check(co_await test.window.setTitle(largest) && test.service.title() == largest,
             "maximum title is accepted");
  largest.push_back('t');
  test.check(!co_await test.window.setTitle(largest), "client refuses oversized titles");
  auto request = test.raw.setTitleRequest();
  request.setTitle(largest.c_str());
  auto rejected = co_await request.send();
  test.check(!rejected.ok() && rejected.status() == SystemCallError::kInvalid &&
                 test.service.title().size() == window::kMaximumTitleBytes,
             "server refuses oversized titles without changing the caption");
  auto illFormed = test.raw.setTitleRequest();
  illFormed.setTitle("caf\xe9");
  auto refusedTitle = co_await illFormed.send();
  test.check(!refusedTitle.ok() && refusedTitle.status() == SystemCallError::kIllegalSequence &&
                 test.service.title().size() == window::kMaximumTitleBytes,
             "server refuses a title that is not UTF-8");
  test.window.stop();
  test.check(!co_await test.window.setTitle("stopped"), "stopped window refuses title changes");
  test.executor.stop();
}

base::Task clipboardTests(Harness &test, bool hosted) {
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach clipboard channel");
  std::string read = "unchanged";
  if (!hosted) {
    test.check(!co_await test.window.readClipboard(read) && read == "unchanged",
               "unsupported clipboard reads preserve the caller's value");
    test.check(!co_await test.window.writeClipboard("refused"),
               "unsupported clipboard writes fail");
    std::vector<std::string> none{"unchanged"};
    test.check(!co_await test.window.clipboardFormats(none) && none.size() == 1,
               "unsupported clipboard format lists preserve the caller's value");
    test.executor.stop();
    co_return;
  }
  std::vector<std::string> formats{"unchanged"};
  test.check(co_await test.window.readClipboard(read) && read.empty() &&
                 co_await test.window.clipboardFormats(formats) && formats.empty(),
             "new clipboard is empty");
  std::string text("bytes\0preserved", 15);
  test.check(co_await test.window.writeClipboard(text),
             "clipboard write preserves embedded NUL bytes");
  auto copiedRequest = test.raw.readClipboardRequest();
  copiedRequest.setFormat("text/plain");
  auto copied = co_await copiedRequest.send();
  test.check(copied.ok() &&
                 std::string(reinterpret_cast<const char *>(copied.results().getData().begin()),
                             copied.results().getData().size()) == text,
             "clipboard storage is shared between dedicated channels");
  std::string inlined(window::kInlineClipboardBytes, 'x');
  test.check(co_await test.window.writeClipboard(inlined) &&
                 co_await test.window.readClipboard(read) && read == inlined,
             "the inline bound fits complete request and reply messages");
  // Past it, the bytes go in a pageset each way, which the reader alone holds.
  std::string large(3 * 1024 * 1024 + 1, 'y');
  large[12345] = 'z';
  uint64_t generation = 0;
  std::vector<window::ClipboardFormat> sized;
  test.check(co_await test.window.writeClipboard(large) &&
                 co_await test.window.readClipboard(read) && read == large &&
                 co_await test.window.clipboardFormats(sized, &generation) && sized.size() == 1 &&
                 sized[0].format == "text/plain" && sized[0].size == large.size() &&
                 generation == test.clipboard.generation,
             "a copy past the inline bound travels in pagesets, with its size listed");
  auto largeRequest = test.raw.readClipboardRequest();
  largeRequest.setFormat("text/plain");
  auto largeRead = co_await largeRequest.send();
  test.check(largeRead.ok() && largeRead.results().getData().size() == 0 &&
                 largeRead.results().getSize() == large.size() &&
                 largeRead.handles.pages.handle().isValid(),
             "a large read is answered in a pageset rather than the message");
  test.check(!co_await test.window.writeClipboard(std::string(), {}) ||
                 test.clipboard.held == nullptr,
             "an empty write clears the clipboard");
  test.check(co_await test.window.writeClipboard(
                 "secret", {.keep = window::ClipboardKeep::kSecret, .expires = 30'000'000}) &&
                 test.clipboard.keep == window::ClipboardKeep::kSecret &&
                 test.clipboard.expires == 30'000'000,
             "a write says what becomes of it and when it expires");

  // A write by hand, without the client's checks: bytes in the message, or `size` bytes from
  // `offset` in `pages`.
  struct RawItem {
    std::string format;
    std::string data;
    uint64_t offset = 0;
    uint64_t size = 0;
  };
  auto rawWrite = [&](std::vector<RawItem> items, base::Pageset pages = {}) {
    auto request = test.raw.writeClipboardRequest();
    auto list = request.initItems(static_cast<unsigned>(items.size()));
    for (unsigned i = 0; i < items.size(); ++i) {
      list[i].setFormat(items[i].format.c_str());
      list[i].setData(capnp::Data::Reader(
          reinterpret_cast<const capnp::byte *>(items[i].data.data()), items[i].data.size()));
      list[i].setOffset(items[i].offset);
      list[i].setSize(items[i].size);
    }
    if (pages.valid()) {
      request.handles.pages = std::move(pages);
    }
    return request.send();
  };
  auto before = test.clipboard.generation;
  auto refused =
      co_await rawWrite({{"text/plain", std::string(window::kInlineClipboardBytes + 1, 'x')}});
  test.check(!refused.ok() && refused.status() == SystemCallError::kInvalid &&
                 test.clipboard.generation == before,
             "server refuses bytes in the message past the inline bound and keeps what it held");
  auto refusedLatin = co_await rawWrite({{"text/plain", "caf\xe9"}});
  test.check(!refusedLatin.ok() && refusedLatin.status() == SystemCallError::kIllegalSequence,
             "server refuses clipboard text that is not UTF-8");
  auto repeated = co_await rawWrite({{"text/plain", "a"}, {"text/plain", "b"}});
  auto unnamed = co_await rawWrite({{"", "a"}});
  auto capital = co_await rawWrite({{"Text/Plain", "a"}});
  auto parameter = co_await rawWrite({{"text/plain;charset=utf-8", "a"}});
  test.check(!repeated.ok() && repeated.status() == SystemCallError::kInvalid && !unnamed.ok() &&
                 unnamed.status() == SystemCallError::kInvalid &&
                 capital.status() == SystemCallError::kInvalid &&
                 parameter.status() == SystemCallError::kInvalid,
             "server refuses a format named twice, or not a MIME type without parameters");

  // Pagesets the compositor could fault or stall copying from, or that do not hold what the items
  // say, are refused before anything is copied.
  constexpr uint64_t kPage = 4096;
  auto pagesWith = [&](PagesetRights rights, uint32_t options = 0) {
    return base::Pageset::create(4 * kPage, options).duplicate(rights);
  };
  constexpr auto kOffered = PagesetRights::kRead | PagesetRights::kAlloc | PagesetRights::kTransfer;
  auto revocable =
      co_await rawWrite({{"text/plain", "", 0, kPage}}, pagesWith(kOffered, kPagesetRevocable));
  auto unclaimable = co_await rawWrite({{"text/plain", "", 0, kPage}},
                                       pagesWith(PagesetRights::kRead | PagesetRights::kTransfer));
  auto beyond = co_await rawWrite({{"text/plain", "", 3 * kPage, 2 * kPage}}, pagesWith(kOffered));
  auto both = co_await rawWrite({{"text/plain", "a", 0, kPage}}, pagesWith(kOffered));
  auto huge = co_await rawWrite({{"text/plain", "", 0, window::kMaximumClipboardBytes + 1}},
                                pagesWith(kOffered));
  test.check(revocable.status() == SystemCallError::kInvalid &&
                 unclaimable.status() == SystemCallError::kInvalid &&
                 beyond.status() == SystemCallError::kInvalid &&
                 both.status() == SystemCallError::kInvalid &&
                 huge.status() == SystemCallError::kInvalid && test.clipboard.generation == before,
             "server refuses a revocable pageset, one it may not claim pages of, one too small, "
             "bytes in both places and more than the clipboard holds");
  // Pages never touched are claimed and read as zeroes, which are not text the writer chose but
  // are UTF-8.
  auto untouched =
      co_await rawWrite({{"application/x-test", "", kPage, kPage}}, pagesWith(kOffered));
  test.check(untouched.ok() && co_await test.window.readClipboard("application/x-test", read) &&
                 read == std::string(kPage, '\0'),
             "pages of a pageset the writer never touched are claimed and copied as zeroes");

  // Files cut or copied: taken only as the program offering them may offer them, which the
  // compositor asks the Open service, each path once, to change them for a cut; data naming none,
  // or a path that is not absolute or holds `..`, is refused before anything is asked.
  std::vector<std::pair<std::vector<std::string>, bool>> asked;
  auto answer = SystemCallError::kAccessDenied;
  test.service.setFileCheck(
      [&](std::vector<std::string> paths, bool write) -> base::Async<SystemCallError> {
        asked.emplace_back(std::move(paths), write);
        co_return answer;
      });
  auto filesItem = [](std::string data) {
    return RawItem{std::string(window::kClipboardFiles), std::move(data)};
  };
  const std::string separator(1, '\0');
  auto relative = co_await rawWrite({filesItem("copy" + separator + "Home/a")});
  auto upward = co_await rawWrite({filesItem("copy" + separator + "/Home/../User")});
  auto none = co_await rawWrite({filesItem("copy")});
  test.check(relative.status() == SystemCallError::kInvalid &&
                 upward.status() == SystemCallError::kInvalid &&
                 none.status() == SystemCallError::kInvalid && asked.empty(),
             "server refuses files cut or copied naming none, or a path not absolute or with ..");
  auto unseen = co_await rawWrite(
      {filesItem("cut" + separator + "/Home/a" + separator + "/Home/a"), {"text/plain", "x"}});
  test.check(unseen.status() == SystemCallError::kAccessDenied && asked.size() == 1 &&
                 asked[0].first == std::vector<std::string>{"/Home/a"} && asked[0].second &&
                 co_await test.window.readClipboard(read) && read != "x",
             "files the program may not offer are refused, a cut asking to change each once");
  answer = SystemCallError::kSuccess;
  auto offered = "copy" + separator + "/Home/b";
  auto seen = co_await rawWrite({filesItem(offered)});
  test.check(seen.ok() && asked.size() == 2 && !asked[1].second &&
                 co_await test.window.readClipboard(window::kClipboardFiles, read) &&
                 read == offered,
             "files the program may offer are taken, a copy asking only to see them");
  // As many as no message holds, each place named twice, which comparing every pair would take
  // seconds over.
  std::string many = "copy";
  for (int index = 0; index < 4000; ++index) {
    auto name = "/Home/Pictures/Holiday/" + std::to_string(index / 2);
    many += separator + (index % 2 ? name + "/" : name);
  }
  test.check(co_await test.window.writeClipboard({{std::string(window::kClipboardFiles), many}}) &&
                 asked.size() == 3 && asked[2].first.size() == 2000 &&
                 asked[2].first[1999] == "/Home/Pictures/Holiday/1999",
             "thousands of files are asked about once each, in the order given");
  test.service.setFileCheck({});

  // Formats: a write offers each, a read takes one, and a format not offered reads as empty.
  std::string files = "copy\n/Home/a\xff";
  test.check(co_await test.window.writeClipboard(
                 {{"application/x-test-files", files}, {"text/plain", "/Home/a"}}) &&
                 co_await test.window.readClipboard("application/x-test-files", read) &&
                 read == files && co_await test.window.readClipboard(read) && read == "/Home/a",
             "the clipboard holds each format a write offers, bytes as they are");
  test.check(co_await test.window.clipboardFormats(formats) &&
                 formats == std::vector<std::string>{"application/x-test-files", "text/plain"},
             "the clipboard lists the formats it holds in the order they were written");
  test.check(co_await test.window.writeClipboard("text only") &&
                 co_await test.window.readClipboard("application/x-test-files", read) &&
                 read.empty(),
             "a write replaces every format, and one not held reads as empty");

  // A large copy is made on another thread, and calls sent while it is are answered as though it
  // were not: a read gets it, and a copy after it replaces it.
  auto pages = base::Pageset::create(8 * 1024 * 1024);
  pages.alloc(0, 8 * 1024 * 1024);
  auto writing =
      rawWrite({{"application/x-test", "", 0, 8 * 1024 * 1024}}, pages.duplicate(kOffered));
  auto readingRequest = test.raw.readClipboardRequest();
  readingRequest.setFormat("application/x-test");
  auto reading = readingRequest.send();
  auto replacing = rawWrite({{"text/plain", "after"}});
  auto wrote = co_await writing;
  auto readBack = co_await reading;
  auto replaced = co_await replacing;
  test.check(wrote.ok() && readBack.ok() &&
                 readBack.results().getSize() == uint64_t{8 * 1024 * 1024} && replaced.ok() &&
                 test.clipboardText() == "after",
             "a read and a copy sent after a large copy wait for it");

  // A window that goes while its copy waits its turn leaves the clipboard alone.
  {
    auto pair = base::Channel::create();
    auto leaving = std::make_unique<compositor::WindowService>(
        test.executor, test.scene, test.buffers, [] {}, 9, "Leaving",
        compositor::WindowService::Reposition{}, compositor::WindowService::Recursor{},
        compositor::WindowService::Dialog{}, compositor::WindowService::Resize{},
        compositor::WindowService::Capture{}, compositor::WindowService::Popup{}, &test.clipboard);
    auto server =
        std::make_unique<rpc::Window::Server>(test.executor, std::move(pair.first), *leaving);
    server->start();
    base::rpc::Client transport(test.executor, std::move(pair.second), rpc::Window::kInterfaceId);
    rpc::Window::Client client(transport);
    transport.start();
    // Answered once the write sent before it has arrived and waits.
    auto arrived = [&]() -> base::Async<bool> {
      auto request = client.setTitleRequest();
      request.setTitle("Still here");
      co_return (co_await request.send()).ok();
    };
    auto before = test.clipboard.generation;
    std::optional turn(co_await test.clipboard.turn.lock());
    auto request = client.writeClipboardRequest();
    auto items = request.initItems(1);
    items[0].setFormat("text/plain");
    items[0].setData(capnp::Data::Reader(reinterpret_cast<const capnp::byte *>("gone"), 4));
    auto unanswered = request.send();
    auto waiting = co_await arrived();
    server.reset();
    leaving.reset();
    turn.reset();
    auto ended = co_await unanswered;
    (void)co_await test.clipboard.turn.lock();
    test.check(waiting && !ended.ok() && test.clipboard.generation == before &&
                   test.clipboardText() == "after",
               "a window that goes while its copy waits changes nothing");
  }
  test.check(co_await test.window.writeClipboard("") && co_await test.window.readClipboard(read) &&
                 read.empty() && co_await test.window.clipboardFormats(formats) && formats.empty(),
             "empty text clears the clipboard");

  ui::State<std::string> value("alpha beta");
  ui::Tree tree;
  tree.update(ui::field("field", "", value.bind(), {.compact = true}));
  tree.layout(160, 40);
  tree.key(ui::Key::Tab);
  ui::Input input;
  window::Event event;
  event.kind = window::Input::kKey;
  // Each key carries the text the compositor's keymap gives it, which Control does not change.
  window::Keymap keymap;
  auto key = [&](::Key physical, ::KeyAction action = ::KeyAction::PRESS) {
    event.kind = window::Input::kKey;
    event.key = static_cast<uint16_t>(physical);
    event.keyAction = static_cast<uint8_t>(action);
    event.text = keymap.key(event.key, event.keyAction);
    auto changed = input.accept(tree, event);
    event.text.clear();
    return changed;
  };
  auto edit = [&](window::Input kind) -> base::Async<bool> {
    test.service.post({static_cast<compositor::Input>(kind)});
    std::vector<window::Event> events;
    if (!co_await test.window.input(events)) {
      test.check(false, "read standard editing request");
      co_return false;
    }
    test.check(events.size() == 1 && events.front().kind == kind,
               "editing request survives Window protocol delivery");
    for (const auto &delivered : events) {
      input.accept(tree, delivered);
    }
    co_return input.clipboardPending();
  };
  key(::Key::LEFT_CONTROL);
  (void)co_await edit(window::Input::kSelectAll);
  test.check(tree.textTarget()->selected == "alpha beta", "Super select-all selects the field");
  for (auto physical : {::Key::C, ::Key::X, ::Key::V}) {
    key(physical);
    test.check(!input.clipboardPending(), "Ctrl C/X/V do not queue clipboard work");
  }
  (void)co_await edit(window::Input::kCopy);
  test.check(input.clipboardPending(), "Super copy request queues clipboard work");
  (void)co_await input.clipboard(tree, test.window);
  test.check(test.clipboardText() == "alpha beta" && value.get() == "alpha beta",
             "copy preserves selected text");
  (void)co_await edit(window::Input::kCut);
  test.check(co_await input.clipboard(tree, test.window) && value.get().empty(),
             "cut copies then deletes selection");
  key(::Key::Z);
  test.check(value.get() == "alpha beta", "Ctrl Z restores a cut selection");
  test.check(co_await test.window.writeClipboard("new\tvalue\r\nignored"),
             "set multiline clipboard fixture");
  (void)co_await edit(window::Input::kPaste);
  test.check(co_await input.clipboard(tree, test.window) && value.get() == "new value",
             "paste replaces selection with the first line and normalized tabs");
  key(::Key::Z);
  test.check(value.get() == "alpha beta", "paste is an independent undo step");
  // A key pressed with Super, which the field takes where it has a use for it and the window's
  // commands hear otherwise.
  auto chord = [&](::Key physical, std::string_view text, bool shift) -> base::Async<bool> {
    compositor::Event pressed;
    pressed.kind = compositor::Input::kChord;
    pressed.code = static_cast<uint16_t>(physical);
    pressed.action = static_cast<uint8_t>(::KeyAction::PRESS);
    pressed.text = text;
    pressed.shift = shift;
    test.service.post(pressed);
    std::vector<window::Event> events;
    if (!co_await test.window.input(events) || events.size() != 1) {
      test.check(false, "read a key pressed with Super");
      co_return false;
    }
    const auto &delivered = events.front();
    test.check(delivered.kind == window::Input::kChord &&
                   delivered.key == static_cast<uint16_t>(physical) &&
                   delivered.keyAction == static_cast<uint8_t>(::KeyAction::PRESS) &&
                   delivered.text == text && delivered.shift == shift,
               "a key pressed with Super survives Window protocol delivery");
    co_return input.accept(tree, delivered);
  };
  test.check(co_await chord(::Key::Z, "Z", true) && value.get() == "new value" &&
                 co_await chord(::Key::Z, "z", false) && value.get() == "alpha beta",
             "Super Shift Z redoes and Super Z undoes");
  test.check(!co_await chord(::Key::F, "f", false) && input.unclaimed() &&
                 input.unclaimed()->chord.text() == "Super+F",
             "a key with Super the field has no use for is the window's commands'");
  // Text inserted without a key goes in whole where typing would, whatever is held.
  {
    constexpr std::string_view kFamily = "\U0001f468\u200d\U0001f469\u200d\U0001f467";
    compositor::Event inserted;
    inserted.kind = compositor::Input::kText;
    inserted.text = kFamily;
    test.service.post(inserted);
    std::vector<window::Event> events;
    test.check(co_await test.window.input(events) && events.size() == 1 &&
                   events.front().kind == window::Input::kText && events.front().text == kFamily,
               "inserted text survives Window protocol delivery");
    key(::Key::LEFT_CONTROL);
    test.check(events.size() == 1 && input.accept(tree, events.front()) && value.get() == kFamily,
               "inserted text replaces the selection, with Control held");
    key(::Key::LEFT_CONTROL, ::KeyAction::RELEASE);
    test.check(tree.undo(false) && value.get() == "alpha beta", "inserted text is undone");
  }
  (void)co_await edit(window::Input::kPaste);
  tree.key(ui::Key::Left);
  test.check(!co_await input.clipboard(tree, test.window) && value.get() == "alpha beta",
             "paste completion does not replace a changed selection");
  (void)co_await edit(window::Input::kPaste);
  auto pending = input.clipboard(tree, test.window);
  event.kind = window::Input::kReset;
  input.accept(tree, event);
  event.kind = window::Input::kFocused;
  input.accept(tree, event);
  test.check(!co_await pending && value.get() == "alpha beta",
             "input reset invalidates in-flight clipboard work even after focus returns");
  test.check(co_await test.window.writeClipboard("\xc3\xa9"), "clipboard can hold non-ASCII text");
  key(::Key::LEFT_CONTROL);
  (void)co_await edit(window::Input::kSelectAll);
  (void)co_await edit(window::Input::kPaste);
  test.check(co_await input.clipboard(tree, test.window) && value.get() == "\xc3\xa9",
             "fields take pasted text beyond ASCII");
  key(::Key::Z);
  test.check(value.get() == "alpha beta", "and undo restores what the paste replaced");
  test.check(co_await test.window.writeClipboard("a\x01"
                                                 "b"),
             "clipboard can hold a control character");
  (void)co_await edit(window::Input::kPaste);
  test.check(!co_await input.clipboard(tree, test.window) && value.get() == "alpha beta",
             "fields reject a paste with a control character without deleting selection");
  test.check(co_await test.window.writeClipboard(""), "empty text clears the clipboard");
  (void)co_await edit(window::Input::kPaste);
  test.check(!co_await input.clipboard(tree, test.window) &&
                 tree.textTarget()->selected == "alpha beta",
             "empty clipboard paste preserves selection");
  auto secret = ui::field("field", "Password", value.bind(), {.compact = true, .secret = true});
  tree.update(std::move(secret));
  tree.selectAll();
  (void)co_await edit(window::Input::kCopy);
  test.check(!input.clipboardPending(), "secret fields do not queue clipboard copies");
  (void)co_await edit(window::Input::kCut);
  test.check(!input.clipboardPending() && value.get() == "alpha beta",
             "secret fields do not queue clipboard cuts");
  test.check(co_await test.window.writeClipboard("replacement"), "write a password to paste");
  (void)co_await edit(window::Input::kPaste);
  test.check(co_await input.clipboard(tree, test.window) && value.get() == "replacement",
             "secret fields still accept clipboard paste");
  test.window.stop();
  read = "unchanged";
  test.check(!co_await test.window.readClipboard(read) && read == "unchanged" &&
                 !co_await test.window.writeClipboard("late"),
             "stopped windows refuse clipboard calls");
  test.executor.stop();
}

// Drag and drop at the Window protocol: what the service checks before the compositor sees a drag,
// and what the window library sends and reads. Where a drag goes is the seat's, which the build
// machine's input routing test checks.
base::Task dragTests(Harness &test) {
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach drag channel");
  test.check(!co_await test.window.drag({{"text/plain", "a"}}, window::kDragMove),
             "a service without drag and drop refuses a drag");

  struct Started {
    std::shared_ptr<const compositor::Clip> items;
    std::vector<window::DragFile> files;
    uint8_t actions = 0;
    bool carries = false;
    unsigned calls = 0;
  } started;
  uint8_t accepted = 0xff;
  bool accepting = true;
  std::vector<window::ClipboardItem> dropped{{"text/uri-list", "file:///Home/a\r\n"}};
  auto droppedClip = clipOf(dropped);
  bool holding = false;
  unsigned canceled = 0;
  test.service.allowDrag(
      [&](std::shared_ptr<const compositor::Clip> items, std::vector<window::DragFile> files,
          uint8_t actions, uint32_t, uint32_t, uint32_t, uint32_t, bool carries,
          desktop::ChannelHandle &, SystemCallError &) {
        started.items = std::move(items);
        started.files = std::move(files);
        started.actions = actions;
        started.carries = carries;
        ++started.calls;
        return true;
      },
      [&](uint8_t action, SystemCallError &error) {
        accepted = action;
        error = SystemCallError::kNotReady;
        return accepting;
      },
      [&]() -> base::Async<std::shared_ptr<const compositor::Clip>> {
        co_return holding ? droppedClip : nullptr;
      },
      [&] { ++canceled; });

  test.check(co_await test.window.drag({{"text/uri-list", "file:///Home/a"}, {"text/plain", "a"}},
                                       window::kDragCopy | window::kDragMove) &&
                 started.calls == 1 && started.actions == 3 &&
                 started.items->formats().size() == 2 &&
                 started.items->formats()[0].name == "text/uri-list" && !started.carries,
             "a drag reaches the compositor with its items and actions");
  test.check(co_await test.window.drag({{"text/plain", "a"}},
                                       {{"/Home/a", true}, {"/Home/b", false}},
                                       window::kDragCopy) &&
                 started.calls == 2 && started.files.size() == 2 &&
                 started.files[0] == window::DragFile{"/Home/a", true} &&
                 started.files[1] == window::DragFile{"/Home/b", false},
             "a drag reaches the compositor with the files it hands over");
  test.check(co_await test.window.drag({{"chromium/x-window-drag", ""}}, {}, window::kDragMove, {},
                                       nullptr, true) &&
                 started.calls == 3 && started.carries,
             "a drag says it carries a window");

  // Files dragged in a file manager's format: a move only of files the program may change, a drag
  // offering copying too copying the rest, and nothing the program does not see.
  bool sees = true, changes = false;
  test.service.setFileCheck(
      [&](std::vector<std::string>, bool write) -> base::Async<SystemCallError> {
        co_return (sees && (changes || !write)) ? SystemCallError::kSuccess
                                                : SystemCallError::kAccessDenied;
      });
  const std::vector<window::ClipboardItem> files{
      {std::string(window::kClipboardFiles), std::string("copy") + '\0' + "/Home/a"}};
  test.check(co_await test.window.drag(files, window::kDragCopy | window::kDragMove) &&
                 started.calls == 4 && started.actions == window::kDragCopy,
             "files the program may not change are dragged to be copied, not moved");
  test.check(!co_await test.window.drag(files, window::kDragMove) && started.calls == 4,
             "files the program may not change were dragged only to be moved");
  sees = false;
  test.check(!co_await test.window.drag(files, window::kDragCopy) && started.calls == 4,
             "files the program does not see were dragged");
  test.service.setFileCheck({});
  auto rawDrag = [&](std::vector<window::ClipboardItem> items, uint8_t actions, uint32_t width,
                     uint32_t height, std::vector<std::string> paths = {}) {
    auto request = test.raw.dragRequest();
    auto list = request.initItems(static_cast<unsigned>(items.size()));
    for (unsigned i = 0; i < items.size(); ++i) {
      list[i].setFormat(items[i].format.c_str());
      list[i].setData(capnp::Data::Reader(
          reinterpret_cast<const capnp::byte *>(items[i].data.data()), items[i].data.size()));
    }
    auto files = request.initFiles(static_cast<unsigned>(paths.size()));
    for (unsigned i = 0; i < paths.size(); ++i) {
      files[i].setPath(paths[i].c_str());
    }
    request.setActions(actions);
    request.setIconWidth(width);
    request.setIconHeight(height);
    return request.send();
  };
  auto none = co_await rawDrag({{"text/plain", "a"}}, 0, 0, 0);
  auto unknown = co_await rawDrag({{"text/plain", "a"}}, 8, 0, 0);
  auto wide = co_await rawDrag({{"text/plain", "a"}}, 1, window::kMaximumDragIcon + 1, 8);
  auto flat = co_await rawDrag({{"text/plain", "a"}}, 1, 8, 0);
  auto latin = co_await rawDrag({{"text/plain", "caf\xe9"}}, 1, 0, 0);
  auto large = co_await rawDrag(
      {{"text/plain", std::string(window::kInlineClipboardBytes + 1, 'x')}}, 1, 0, 0);
  auto relative = co_await rawDrag({{"text/plain", "a"}}, 1, 0, 0, {"Home/a"});
  auto parent = co_await rawDrag({{"text/plain", "a"}}, 1, 0, 0, {"/Home/../User"});
  auto many = co_await rawDrag({{"text/plain", "a"}}, 1, 0, 0,
                               std::vector<std::string>(window::kMaximumDragFiles + 1, "/Home/a"));
  // Items as large as the clipboard holds, in a pageset never touched, leave no room for a path.
  auto heavyRequest = test.raw.dragRequest();
  auto heavyItems = heavyRequest.initItems(1);
  heavyItems[0].setFormat("text/plain");
  heavyItems[0].setSize(window::kMaximumClipboardBytes - 4);
  heavyRequest.handles.pages = base::Pageset::create(window::kMaximumClipboardBytes);
  heavyRequest.initFiles(1)[0].setPath("/Home/a");
  heavyRequest.setActions(1);
  auto heavy = co_await heavyRequest.send();
  test.check(
      none.status() == SystemCallError::kInvalid && unknown.status() == SystemCallError::kInvalid &&
          wide.status() == SystemCallError::kInvalid && flat.status() == SystemCallError::kInvalid,
      "the service refuses a drag offering nothing, an unknown action or a bad icon size");
  test.check(latin.status() == SystemCallError::kIllegalSequence &&
                 large.status() == SystemCallError::kInvalid && started.calls == 4,
             "and items the clipboard would refuse, before the compositor sees them");
  test.check(relative.status() == SystemCallError::kInvalid &&
                 parent.status() == SystemCallError::kInvalid &&
                 many.status() == SystemCallError::kInvalid &&
                 heavy.status() == SystemCallError::kInvalid && started.calls == 4,
             "and files that are not absolute paths, too many, or past the clipboard's bytes");

  test.check(co_await test.window.acceptDrag(window::kDragMove) && accepted == window::kDragMove,
             "an answer reaches the compositor");
  accepting = false;
  test.check(!co_await test.window.acceptDrag(window::kDragCopy),
             "and its refusal reaches the window");

  std::vector<window::ClipboardItem> read{{"unchanged", ""}};
  test.check(!co_await test.window.dropped(read) && read.size() == 1 &&
                 read[0].format == "unchanged",
             "nothing dropped reads as a failure, leaving what was there");
  holding = true;
  test.check(co_await test.window.dropped(read) && read.size() == 1 &&
                 read[0].format == "text/uri-list" && read[0].data == dropped[0].data,
             "what was dropped is read, bytes as they are");
  test.check(co_await test.window.cancelDrag() && canceled == 1, "a cancel reaches the compositor");

  // A window that may not be placed refuses; one that may hears the placement, and the compositor's
  // refusal reaches it.
  test.check(!co_await test.window.place(5), "a service without placing refuses to place");
  uint32_t placed = 0;
  test.service.allowPlace([&](uint32_t placement) {
    placed = placement;
    return placement == 5 ? SystemCallError::kSuccess : SystemCallError::kNotFound;
  });
  test.check(co_await test.window.place(5) && placed == 5, "a placement reaches the compositor");
  test.check(!co_await test.window.place(6) && placed == 6, "and its refusal reaches the window");

  // The drag's events carry their actions and formats through the protocol.
  compositor::Event enter;
  enter.kind = compositor::Input::kDragEnter;
  enter.x = 7;
  enter.y = 9;
  enter.dragActions = window::kDragCopy | window::kDragLink;
  enter.formats = {"text/uri-list", "text/plain"};
  test.service.post(enter);
  compositor::Event drop;
  drop.kind = compositor::Input::kDrop;
  drop.dragAction = window::kDragLink;
  test.service.post(drop);
  compositor::Event ended;
  ended.kind = compositor::Input::kDragEnded;
  ended.placement = 9;
  test.service.post(ended);
  std::vector<window::Event> events;
  test.check(co_await test.window.input(events) && events.size() == 3 &&
                 events[0].kind == window::Input::kDragEnter && events[0].x == 7 &&
                 events[0].dragActions == 5 && events[0].formats == enter.formats &&
                 events[1].kind == window::Input::kDrop &&
                 events[1].dragAction == window::kDragLink &&
                 events[2].kind == window::Input::kDragEnded && events[2].placement == 9,
             "drag events arrive with their actions, formats and placement");

  // The toolkit's reader answers a drag over a table with what the table chooses, and gives it what
  // a drop there holds.
  std::vector<std::string> landed;
  ui::State<std::optional<size_t>> chosen(std::nullopt);
  ui::State<ui::TableSort> order(ui::TableSort{"name", false});
  ui::Table rows;
  rows.columns = {{"name", "Name"}};
  rows.count = 2;
  rows.row = [](size_t) { return ui::TableRow{ui::Icon::File, {"row"}}; };
  rows.selected = chosen.bind();
  rows.sort = order.bind();
  rows.dropping = [](const ui::TableSpot &at, const ui::DragOffer &offer) {
    return offer.holds("text/uri-list") ? ui::TableDrop{window::kDragCopy, at.row}
                                        : ui::TableDrop{};
  };
  rows.dropped = [&](const ui::TableSpot &, uint8_t, std::vector<window::ClipboardItem> items) {
    for (auto &item : items) {
      landed.push_back(item.data);
    }
  };
  ui::Tree tree;
  tree.update(ui::table("rows", std::move(rows)));
  tree.layout(160, 120);
  ui::Input reader;
  auto row = ui::TableGeometry::of(*tree.find("rows")).row(0);
  window::Event over;
  over.kind = window::Input::kDragEnter;
  over.x = static_cast<int32_t>(row.x + 10);
  over.y = static_cast<int32_t>(row.y + 9);
  over.formats = {"text/uri-list"};
  over.dragActions = window::kDragCopy | window::kDragMove;
  accepting = true;
  accepted = 0xff;
  reader.accept(tree, over);
  test.check(reader.dragPending(), "a drag over the table has an answer to send");
  (void)co_await reader.drag(tree, test.window);
  test.check(accepted == window::kDragCopy && !reader.dragPending(),
             "the toolkit answers a drag over a table with the table's choice");
  window::Event landing;
  landing.kind = window::Input::kDrop;
  landing.x = over.x;
  landing.y = over.y;
  landing.dragAction = window::kDragCopy;
  reader.accept(tree, landing);
  test.check(reader.dragPending() && co_await reader.drag(tree, test.window) &&
                 landed == std::vector<std::string>{dropped[0].data},
             "and gives the table what was dropped on it");

  // Many entries carrying the most formats there can be still arrive, over several reads, each of
  // which fits a message.
  enter.formats.clear();
  for (size_t index = 0; index < window::kMaximumClipboardFormats; ++index) {
    enter.formats.push_back(std::string(window::kMaximumClipboardFormat - 1, 'a') +
                            static_cast<char>('0' + index));
  }
  for (int index = 0; index < 40; ++index) {
    test.service.post(enter);
  }
  size_t reads = 0, entered = 0;
  while (entered < 40 && co_await test.window.input(events)) {
    ++reads;
    for (const auto &event : events) {
      entered += event.kind == window::Input::kDragEnter && event.formats == enter.formats;
    }
  }
  test.check(entered == 40 && reads > 1,
             "a run of entries too large for one message is read in several");
  test.executor.stop();
}

base::Task watch(Harness &test, bool &finished) {
  (void)co_await test.window.reconfigured();
  finished = true;
}

base::Task libraryTests(Harness &test, bool &watchFinished) {
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach window channel");
  if (!test.window.valid()) {
    test.executor.stop();
    co_return;
  }

  // Deliver the dismissal marker through the real Window channel, after popup cleanup could
  // already have happened, then verify both release-activated buttons and press-opened combos.
  shell::Model model;
  model.workspaces = {{.identifier = 1, .name = "Main", .displayed = true}};
  model.shownWorkspace = 1;
  unsigned opened = 0;
  model.launcher = [&] { ++opened; };
  model.workspaceMenu = [&](uint32_t) { ++opened; };
  // Two items whose icons open sliders, as brightness and volume do.
  std::vector<ui::Element> items;
  std::vector<std::unique_ptr<shell::Item>> published;
  for (const char *service : {"brightness", "volume"}) {
    auto item = std::make_unique<shell::Item>(service);
    bar::State state;
    state.shown = true;
    state.icon.picture = bar::Picture::Brightness;
    state.popup = bar::Popup::Level;
    item->receive(std::move(state));
    items.push_back(shell::itemIcon(*item, {model.lifetime.token(), [&] { ++opened; }}));
    published.push_back(std::move(item));
  }
  ui::Tree tree;
  ui::Input input;
  tree.update(model.view(std::move(items)));
  tree.layout(800, 28, 3);
  auto click = [&](const ui::Id &target, bool dismissed,
                   const ui::Id &trigger) -> base::Async<bool> {
    const auto *node = tree.find(target);
    test.check(node != nullptr, "popup trigger exists");
    if (!node) {
      co_return false;
    }
    compositor::Event event;
    event.kind = compositor::Input::kButton;
    event.x = static_cast<int32_t>(node->bounds.x + node->bounds.width / 2);
    event.y = static_cast<int32_t>(node->bounds.y + node->bounds.height / 2);
    event.code = static_cast<uint16_t>(::Button::LEFT);
    for (auto action : {::ButtonAction::PRESS, ::ButtonAction::RELEASE}) {
      event.action = static_cast<uint8_t>(action);
      event.dismissedPopup = dismissed && action == ::ButtonAction::PRESS;
      test.service.post(event);
      std::vector<window::Event> delivered;
      test.check(co_await test.window.input(delivered), "read popup trigger input");
      test.check(delivered.size() == 1 && delivered.front().dismissedPopup == event.dismissedPopup,
                 "popup dismissal survives Window protocol delivery");
      for (const auto &carried : delivered) {
        input.accept(tree, carried, trigger);
      }
    }
    co_return true;
  };
  for (const ui::Id trigger : {"launcher", "brightness", "volume", "workspace-1"}) {
    auto before = opened;
    co_await click(trigger, true, trigger);
    test.check(opened == before, "a dismissed shell popup does not reopen on release");
    co_await click(trigger, false, trigger);
    test.check(opened == before + 1, "the next click opens the shell popup normally");
    co_await click(trigger, true, trigger == "volume" ? "brightness" : "volume");
    test.check(opened == before + 2, "a dismissing click on another shell trigger still opens it");
  }
  ui::State<std::string> choice("First");
  tree.update(ui::comboBox("combo", {"First", "Second"}, choice.bind()));
  tree.layout(200, 50);
  co_await click("combo", true, "combo");
  test.check(ui::ComboBox::opened(tree).empty(),
             "a dismissed combo popup does not reopen on press");
  co_await click("combo", false, "combo");
  test.check(ui::ComboBox::opened(tree) == "combo",
             "the next click opens the combo popup normally");
  tree.cancel();

  // The pointer's side buttons, as they come up, and a touchpad's swipe across, as its fingers
  // lift, ask for the window's back and forward commands; the swipe's phases cross the Window
  // protocol to say where it begins and ends.
  {
    auto asked = [&](compositor::Event event) -> base::Async<std::string> {
      // Away from every control, so nothing in the tree takes the scrolling.
      event.x = -100;
      event.y = -100;
      test.service.post(event);
      std::vector<window::Event> delivered;
      test.check(co_await test.window.input(delivered) && delivered.size() == 1,
                 "read navigation input");
      std::string id;
      for (const auto &carried : delivered) {
        test.check(carried.scrollPhase == static_cast<window::ScrollPhase>(event.scrollPhase),
                   "a scroll's phase survives Window protocol delivery");
        input.accept(tree, carried);
        id = input.unclaimedCommand();
      }
      co_return id;
    };
    auto button = [&](::Button which, ::ButtonAction action) {
      compositor::Event event;
      event.kind = compositor::Input::kButton;
      event.code = static_cast<uint16_t>(which);
      event.action = static_cast<uint8_t>(action);
      return event;
    };
    test.check((co_await asked(button(::Button::BACK, ::ButtonAction::PRESS))).empty(),
               "the back button asks for nothing as it goes down");
    test.check(co_await asked(button(::Button::BACK, ::ButtonAction::RELEASE)) == "back",
               "and goes back as it comes up");
    (void)co_await asked(button(::Button::FORWARD, ::ButtonAction::PRESS));
    test.check(co_await asked(button(::Button::FORWARD, ::ButtonAction::RELEASE)) == "forward",
               "the forward button goes forward");
    auto arrow = [&](::Key which, ::KeyAction action) {
      compositor::Event event;
      event.kind = compositor::Input::kKey;
      event.code = static_cast<uint16_t>(which);
      event.action = static_cast<uint8_t>(action);
      return event;
    };
    (void)co_await asked(arrow(::Key::LEFT_ALT, ::KeyAction::PRESS));
    test.check(co_await asked(arrow(::Key::LEFT, ::KeyAction::PRESS)) == "back" &&
                   co_await asked(arrow(::Key::RIGHT, ::KeyAction::PRESS)) == "forward",
               "Alt with an arrow no control takes goes back and forward");
    (void)co_await asked(arrow(::Key::LEFT_ALT, ::KeyAction::RELEASE));
    test.check((co_await asked(arrow(::Key::LEFT, ::KeyAction::PRESS))).empty(),
               "and the arrow alone asks for nothing");

    auto swipe = [&](int32_t across, int32_t down) -> base::Async<std::string> {
      using compositor::ScrollPhase;
      std::string id;
      for (auto phase : {ScrollPhase::kBegan, ScrollPhase::kChanged, ScrollPhase::kEnded,
                         ScrollPhase::kMomentumEnded}) {
        compositor::Event event;
        event.kind = compositor::Input::kScroll;
        event.scrollPhase = phase;
        if (phase == ScrollPhase::kBegan || phase == ScrollPhase::kChanged) {
          event.scrollHorizontal = across / 2;
          event.scrollVertical = down / 2;
        }
        auto heard = co_await asked(event);
        if (!heard.empty()) {
          test.check(phase == ScrollPhase::kEnded, "a swipe acts as its fingers lift");
          id = heard;
        }
      }
      co_return id;
    };
    test.check(co_await swipe(-480, 0) == "back", "a swipe toward what is on the left goes back");
    test.check(co_await swipe(480, 60) == "forward", "and one the other way forward");
    test.check((co_await swipe(-200, 0)).empty(), "a short one does nothing");
    test.check((co_await swipe(-480, -400)).empty(), "nor does one that is mostly down");
  }

  for (bool focused : {true, false}) {
    compositor::Event event;
    event.kind = focused ? compositor::Input::kFocused : compositor::Input::kUnfocused;
    test.service.post(event);
    // Shown for one pass and hidden for the other.
    event.kind = focused ? compositor::Input::kShown : compositor::Input::kHidden;
    test.service.post(event);
    test.service.close();
    event.kind = compositor::Input::kMotion;
    for (int i = 0; i < 256; ++i) {
      test.service.post(event);
    }
    std::vector<window::Event> recovered;
    test.check(co_await test.window.input(recovered), "read after input queue overflow");
    test.check(
        recovered.size() >= 6 && recovered[0].kind == window::Input::kReset &&
            recovered[1].kind == (focused ? window::Input::kFocused : window::Input::kUnfocused) &&
            recovered[2].kind == window::Input::kCaptureChanged && !recovered[2].captured &&
            recovered[3].kind == window::Input::kKeyboardCaptureChanged && !recovered[3].captured &&
            recovered[4].kind == (focused ? window::Input::kShown : window::Input::kHidden) &&
            recovered[5].kind == window::Input::kClose,
        "overflow restores focus, capture and visibility, and preserves the close request");
  }
  // Asked to close twice before reading it, and again after keeping the window.
  for (bool stopping : {false, true}) {
    test.service.close();
    test.service.close(stopping);
    std::vector<window::Event> asked;
    test.check(co_await test.window.input(asked), "read a close request");
    test.check(asked.size() == 1 && asked[0].kind == window::Input::kClose &&
                   asked[0].stopping == stopping,
               "a window that stays open is asked to close once each time, and told when the "
               "computer is stopping");
  }
  for (uint32_t iteration = 0; iteration < 16; ++iteration) {
    auto frame = co_await test.window.acquire();
    test.check(frame.valid(), "acquire across repeated configuration changes");
    if (!frame.valid()) {
      break;
    }
    auto before = frame.surface();
    auto held = std::move(frame);
    test.check(!frame.valid() && held.valid(), "moving transfers the lease");
    test.service.reconfigure(41 + iteration, 31 + iteration, 120 + (iteration % 3) * 30);
    test.check(co_await test.window.reconfigured(), "watch configuration change");
    before.rowAt(0)[0] = 0x112233;
    test.check(held.surface().pixels == before.pixels, "resize preserves held memory");
    test.check(co_await test.window.commit(std::move(held), nullptr, 0) ==
                   window::CommitResult::kReconfigured,
               "obsolete lease requires redraw");
    auto current = co_await test.window.acquire();
    test.check(current.valid(), "retire obsolete allocation before next acquisition");
    if (!current.valid()) {
      break;
    }
    paint(current, 0x223344 + iteration);
    auto surface = current.surface();
    window::Rectangle full{0, 0, surface.width, surface.height};
    test.check(co_await test.window.commit(std::move(current), &full, 1) ==
                   window::CommitResult::kPresented,
               "present resized frame");
  }

  auto stale = co_await test.window.acquire();
  test.check(stale.valid(), "acquire before unseen configuration");
  test.service.reconfigure(70, 60, 180);
  test.check(co_await test.window.commit(std::move(stale), nullptr, 0) ==
                 window::CommitResult::kReconfigured,
             "refresh after server rejects stale frame");
  test.check(test.window.configuration().width == 70, "refresh supplies current configuration");

  auto pendingFrame = co_await test.window.acquire();
  test.check(pendingFrame.valid(), "acquire shutdown frame");
  if (pendingFrame.valid()) {
    paint(pendingFrame, 0x556677);
    test.hold = true;
    test.submitted.signaled = false;
    auto pending = test.window.commit(std::move(pendingFrame), nullptr, 0);
    co_await test.submitted;
    auto forbidden = co_await test.window.acquire();
    test.check(!forbidden.valid(), "submitted buffer is unavailable for writing");
    test.executor.spawn(watch(test, watchFinished));
    auto barrier = test.raw.configureRequest();
    barrier.setSince(0);
    test.check((co_await barrier.send()).ok() && !watchFinished,
               "configuration watch remains pending before shutdown");
    test.window.stop();
    test.check(co_await pending == window::CommitResult::kFailed,
               "shutdown cancels pending presentation");
    test.present();
  }
  test.executor.stop();
}
// What a program writes reaches a Terminal's screen with a carriage return before each newline.
void writeTo(terminal::Escape &escape, std::string_view text) {
  auto processed = terminal::Discipline::processed(text);
  escape.write(processed.data(), processed.size());
}

void endLine(terminal::Screen &screen) {
  screen.put('\r');
  screen.put('\n');
}

base::Task terminalTests(Harness &test) {
  test.service.reconfigure(120, 80, 120);
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach Terminal window");
  terminal::Screen screen;
  test.check(screen.attach(test.window, ui::Appearance{}.monospace),
             "allocate Terminal backing image");
  if (!screen.valid()) {
    test.executor.stop();
    co_return;
  }
  test.hold = true;
  screen.put('A');
  auto showing = screen.show(true);
  co_await test.submitted;
  terminal::Escape escape(screen);
  auto write = [&](std::string_view text) { writeTo(escape, text); };
  write("\33]2;during presentation\7");
  screen.put('B');
  screen.moveTo(0, 0);
  test.check(co_await screen.show(true), "cursor edit during presentation");
  test.present();
  auto first = test.pixels;
  co_await test.submitted;
  test.hold = false;
  test.present();
  test.check(co_await showing, "drain Terminal updates made during presentation");
  test.check(test.service.title() == "during presentation",
             "Terminal carries titles received during a content commit");
  auto delayed = test.pixels;
  test.check(first != delayed, "pending text and cursor edits reach a later frame");
  test.check(screen.resize(), "rebuild Terminal reference from retained cells");
  test.check(co_await screen.show(true), "present complete Terminal reference");
  test.check(test.pixels == delayed, "incremental Terminal output matches complete redraw");

  auto redecorations = test.redecorations;
  test.hold = true;
  write("\33]0;first\7\33]2;latest\33\\");
  test.check(co_await screen.show(true) && test.service.title() == "latest" &&
                 test.redecorations == redecorations + 1 && test.pixels == delayed,
             "title-only output coalesces updates and preserves Terminal content");
  write("\33]2;\7");
  test.check(co_await screen.show(true) && test.service.title().empty(),
             "title-only empty OSC clears the Terminal caption");
  test.hold = false;

  screen.eraseDisplay(terminal::Erase::kAll);
  screen.moveTo(0, 0);
  write("\33[38;5;226m┌─┐\33[0m\n→44°F");
  test.check(co_await screen.show(true), "present UTF-8 Terminal cells");
  auto unicode = test.pixels;
  test.check(screen.resize() && co_await screen.show(true),
             "rebuild Terminal image from retained Unicode cells");
  test.check(test.pixels == unicode, "Unicode cells survive Terminal image reallocation");
  screen.eraseDisplay(terminal::Erase::kAll);
  screen.moveTo(0, 0);
  screen.setForeground({255, 255, 0});
  for (char32_t character : std::u32string_view(U"┌─┐")) {
    screen.put(character);
  }
  screen.resetForeground();
  endLine(screen);
  for (char32_t character : std::u32string_view(U"→44°F")) {
    screen.put(character);
  }
  test.check(co_await screen.show(true) && test.pixels == unicode,
             "UTF-8 Terminal output matches Unicode glyph drawing and cell positions");

  // Columns follow wcwidth(), as the programs writing them count (library/text.md): a wide
  // character takes two cells, a combining mark none, and writing over half of a wide character
  // blanks all of it. Each is checked against the same cells reached by moving the cursor.
  auto drawn = [&](std::string_view text) -> base::Async<std::vector<uint32_t>> {
    write("\33[H\33[2J");
    write(text);
    co_await screen.show(false);
    co_return test.pixels;
  };
  test.check(co_await drawn("\xe6\x97\xa5"
                            "a") == co_await drawn("\xe6\x97\xa5\33[3Ga"),
             "a wide character takes two cells");
  test.check(co_await drawn("e\xcc\x81x") == co_await drawn("e\xcc\x81\33[2Gx"),
             "a combining mark takes no cell");
  test.check(co_await drawn("e\xcc\x81") != co_await drawn("e"),
             "a combining mark is drawn with its character");
  test.check(co_await drawn("\xe6\x97\xa5\33[2Gb") == co_await drawn("\33[2Gb"),
             "writing over half a wide character blanks all of it");

  screen.eraseDisplay(terminal::Erase::kAll);
  screen.moveTo(0, 0);
  write("HHH");
  test.check(co_await screen.show(true), "present regular Terminal reference");
  auto regular = test.pixels;
  auto weightColumns = screen.columns();
  auto weightRows = screen.rows();
  write("\r\33[1mHHH\33[22m");
  test.check(co_await screen.show(true) && test.pixels != regular &&
                 screen.columns() == weightColumns && screen.rows() == weightRows,
             "SGR bold changes glyph coverage without changing the grid");
  auto bold = test.pixels;
  test.check(screen.resize() && co_await screen.show(true) && test.pixels == bold,
             "retained bold cells survive Terminal image reallocation");
  write("\rHHH");
  test.check(co_await screen.show(true) && test.pixels == regular,
             "SGR normal intensity restores regular glyph coverage");
  write("\r\33[1mHHH\33[0m");
  test.check(co_await screen.show(true) && test.pixels == bold,
             "SGR reset preserves the weight of cells already written");
  // vi clears the screen and redraws all of it for most edits.
  auto commits = test.commits;
  write("\33[H\33[2J\33[1mHHH\33[0m");
  test.check(co_await screen.show(true) && test.commits == commits && test.pixels == bold,
             "redrawing cells with what they already show sends no frame");
  // Each frame copies only what its buffer lacks, which differs between the two buffers when
  // consecutive frames change different rows. The last buffer must still hold the whole image.
  for (uint32_t row = 0; row < std::min(screen.rows(), 4u); ++row) {
    screen.moveTo(row, row);
    write(row % 2 ? "\33[1mrow\33[0m" : "row");
    test.check(co_await screen.show(true), "present a change to one row");
  }
  test.scene.damageWindow(1, {0, 0, screen.width(), screen.height()});
  test.present();
  auto incremental = test.pixels;
  test.check(screen.resize() && co_await screen.show(true) && test.pixels == incremental,
             "frames copied by buffer age hold the complete Terminal image");

  // Cells name their colors, so a new scheme recolors what is already drawn, and what shows after
  // the change is what a whole redraw in that scheme draws.
  write("\33[H\33[2J\33[31mred\33[0m plain");
  test.check(co_await screen.show(true), "present cells in the default scheme");
  auto classic = test.pixels;
  auto paper = screen.scheme();
  paper.foreground = 0x000000;
  paper.background = 0xffffff;
  paper.palette[1] = 0x00aa00;
  screen.setScheme(paper);
  test.check(co_await screen.show(true) && test.pixels != classic,
             "a new scheme recolors the cells on screen");
  auto recolored = test.pixels;
  test.check(screen.resize() && co_await screen.show(true) && test.pixels == recolored,
             "a scheme change repaints as completely as a redraw");
  screen.setScheme({});
  test.check(co_await screen.show(true) && test.pixels == classic,
             "the default scheme draws the cells as they were");

  // The installed schema and the screen agree on what a scheme's colors are called: Classic is the
  // built-in scheme, and Paper changes only what it names.
  settings::Diagnostic settingsError;
  auto installed = settings::domain::open({}, "apps.terminal", settingsError);
  const auto *shippedClassic = installed ? installed->get("schemes.Classic") : nullptr;
  const auto *shippedPaper = installed ? installed->get("schemes.Paper") : nullptr;
  test.check(shippedClassic &&
                 terminal::Screen::Scheme::from(*shippedClassic) == terminal::Screen::Scheme{},
             "the shipped Classic scheme is the Terminal's built-in one");
  if (shippedPaper) {
    auto shipped = terminal::Screen::Scheme::from(*shippedPaper);
    test.check(shipped.foreground == 0x000000 && shipped.background == 0xffffff &&
                   shipped.palette[7] == 0x808080 && shipped.palette[1] == 0x800000,
               "the shipped Paper scheme reads as its schema describes it");
  } else {
    test.check(false, "the installed Terminal settings hold a Paper scheme");
  }

  auto boldFont = ui::Appearance{}.monospace;
  boldFont.bold = true;
  terminal::Screen boldReference;
  test.check(boldReference.attach(test.window, boldFont), "open configured bold Terminal font");
  for (char32_t character : std::u32string_view(U"HHH")) {
    boldReference.put(character);
  }
  test.check(co_await boldReference.show(true) && test.pixels == bold,
             "SGR bold uses the installed bold font's glyphs");
  // The proportional reference family has wider maximum advances, so changing to it narrows the
  // grid. Keep the text and cursor inside the dimensions of both fonts.
  screen.eraseDisplay(terminal::Erase::kAll);
  screen.moveTo(0, 0);
  write("\33[1mH\33[0m");
  test.check(co_await screen.show(true), "present a bold cell before changing font family");
  auto retainedBold = test.pixels;
  test.check(screen.restyle(ui::Font{"Noto Sans", 12, false}) && co_await screen.show(true),
             "restyle both Terminal weights to another installed family");
  test.check(screen.restyle(ui::Appearance{}.monospace) && co_await screen.show(true) &&
                 test.pixels == retainedBold,
             "restyling restores retained cells and their bold weight");

  // A larger terminal font makes larger cells, so fewer of them fit the same window.
  auto columns = screen.columns();
  auto larger = ui::Appearance{}.monospace;
  larger.size *= 2;
  test.check(screen.restyle(larger) && screen.columns() < columns,
             "a larger terminal font lays out fewer columns");
  test.check(screen.restyle(ui::Appearance{}.monospace) && screen.columns() == columns,
             "and the default font lays them out again");
  for (uint32_t scale : {120u, 150u, 180u, 240u}) {
    test.service.reconfigure(127, 95, scale);
    test.check(co_await test.window.reconfigured(), "receive Terminal scale change");
    test.check(screen.resize(), "resize Skia Terminal image");
    screen.eraseDisplay(terminal::Erase::kAll);
    screen.moveTo(0, 0);
    for (uint32_t row = 0; row < screen.rows() + 2; ++row) {
      screen.put(static_cast<char>('A' + row));
      endLine(screen);
    }
    screen.put('Z');
    test.check(co_await screen.show(true), "present scrolled Terminal");
    auto scrolled = test.pixels;
    screen.moveTo(0, 0);
    test.check(co_await screen.show(true), "move inverted Terminal cursor");
    screen.moveTo(screen.rows() - 1, 1);
    test.check(co_await screen.show(true), "restore inverted Terminal cursor");
    test.check(test.pixels == scrolled, "cursor inversion is reversible");
    test.check(co_await screen.show(false) && test.pixels != scrolled,
               "presenting without the cursor lifts it");
    test.check(co_await screen.show(true) && test.pixels == scrolled,
               "presenting with the cursor restores it");
    test.check(screen.resize(), "rebuild scrolled Terminal from cells");
    test.check(co_await screen.show(true), "present rebuilt Terminal");
    test.check(test.pixels == scrolled, "Skia scrolling matches complete cell redraw");

    // Scrolling moves the pixels of rows painted in an earlier frame rather than painting them
    // again, with the cursor lifted from the row it was on.
    screen.moveTo(screen.rows() - 1, 1);
    for (char line : {'1', '2', '3'}) {
      endLine(screen);
      screen.setBackground({0x20, 0x40, 0x60});
      screen.put(line);
      screen.resetBackground();
    }
    test.check(co_await screen.show(true), "present lines scrolled over painted ones");
    auto moved = test.pixels;
    test.check(screen.resize() && co_await screen.show(true), "rebuild moved Terminal from cells");
    test.check(test.pixels == moved, "moved rows match complete cell redraw");
  }
  test.executor.stop();
}

base::Task terminalScrollbackTests(Harness &test) {
  test.service.reconfigure(120, 80, 120);
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach scrollback test window");
  terminal::Screen screen, reference;
  test.check(screen.attach(test.window, ui::Appearance{}.monospace) &&
                 reference.attach(test.window, ui::Appearance{}.monospace),
             "allocate scrollback and reference grids");
  if (!screen.valid() || !reference.valid()) {
    test.executor.stop();
    co_return;
  }

  auto sameText = [&](const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
    if (a.size() != b.size()) {
      return false;
    }
    // The harness composites each client into its fixed surface. Exclude the gutter and the
    // filtered pixel at its boundary when comparing a history view with a text-only reference.
    auto width = static_cast<uint32_t>(test.surface->width());
    auto textRight =
        static_cast<uint32_t>(static_cast<uint64_t>(screen.textWidth()) * width / screen.width()) -
        1;
    for (int y = 0; y < test.surface->height(); ++y) {
      auto first = static_cast<size_t>(y) * width;
      if (!std::equal(a.begin() + first, a.begin() + first + textRight, b.begin() + first)) {
        return false;
      }
    }
    return true;
  };
  auto columns = screen.columns();
  test.check(screen.textWidth() + window::pixelsFor(static_cast<uint32_t>(ui::ScrollBar::kWidth),
                                                    test.window.configuration().scale) ==
                 screen.width(),
             "Terminal reserves a scaled scrollbar gutter");

  auto row = [](terminal::Screen &target, uint32_t index) {
    target.setForeground({0x90, static_cast<uint8_t>(index), 0xe0});
    target.setBackground({static_cast<uint8_t>(index), 0x20, 0x40});
    target.setStyle(terminal::Style::kBold, index % 2 == 0);
    for (uint32_t column = 0; column < target.columns(); ++column) {
      target.put(column ? U'A' + index % 26 : U'┌');
    }
    target.resetForeground();
    target.resetBackground();
    target.setStyle(terminal::Style::kBold, false);
  };
  auto expected = [&](uint32_t first) {
    reference.eraseDisplay(terminal::Erase::kAll);
    for (uint32_t y = 0; y < reference.rows(); ++y) {
      reference.moveTo(y, 0);
      row(reference, first + y);
    }
  };

  screen.scrollView(100);
  test.check(screen.viewOffset() == 0, "empty scrollback keeps the live view");
  uint32_t next = 0;
  for (; next < screen.rows() + 4; ++next) {
    row(screen, next);
    endLine(screen);
  }
  test.check(screen.scrollbackRows() == 5, "rows leaving the live grid enter history");
  test.check(screen.columns() == columns && screen.scrollBar().shown,
             "history shows the scrollbar without changing the grid width");
  test.check(co_await screen.show(true), "present live output before browsing history");
  auto live = test.pixels;

  expected(3);
  test.check(co_await reference.flush(), "paint history reference without a cursor");
  auto history = test.pixels;
  screen.scrollView(2);
  test.check(co_await screen.show(true) && sameText(test.pixels, history),
             "scrollback retains text and colors and hides the cursor");
  for (uint32_t count = 0; count < 2; ++count, ++next) {
    row(screen, next);
    endLine(screen);
  }
  auto anchored = test.pixels;
  test.check(screen.viewOffset() == 4 && co_await screen.show(true) &&
                 sameText(test.pixels, history),
             "output anchors a view spanning history and live rows");
  test.check(test.pixels != anchored,
             "anchored output updates the scrollbar while the text stays fixed");
  test.check(screen.resize() && co_await screen.show(true) && sameText(test.pixels, history),
             "reallocating the image preserves the historical view");

  screen.scrollView(-static_cast<int64_t>(terminal::Screen::kDefaultScrollback));
  test.check(screen.viewOffset() == 0 && co_await screen.show(true) && test.pixels != live,
             "returning to the live grid shows output received while browsing");
  live = test.pixels;
  screen.scrollView(1);
  test.check(co_await screen.show(true), "show history before returning to live");
  screen.scrollView(-1);
  test.check(co_await screen.show(true) && test.pixels == live,
             "view navigation restores the live cursor and pixels");

  screen.wheel(20);
  test.check(screen.viewOffset() == 0, "smooth wheel scrolling retains a partial row");
  screen.wheel(20);
  test.check(screen.viewOffset() == 1, "smooth wheel scrolling accumulates a whole row");
  screen.wheel(120);
  test.check(screen.viewOffset() == 4, "one wheel detent scrolls three rows");
  screen.wheel(-160);
  test.check(screen.viewOffset() == 0, "reverse wheel scrolling returns to live");

  auto pointer = [&](window::Input kind, float x, float y, uint8_t action = 0) {
    window::Event event;
    event.kind = kind;
    event.x = static_cast<int32_t>(x);
    event.y = static_cast<int32_t>(y);
    event.button = 1;
    event.buttonAction = action;
    screen.pointer(event, 0, false);
  };
  auto bar = screen.scrollBar();
  auto centerX = bar.bar.x + bar.bar.width / 2;
  pointer(window::Input::kButton, centerX, bar.up.y + bar.up.height / 2, 1);
  test.check(screen.viewOffset() == 1 && screen.repeating() && screen.repeat() &&
                 screen.viewOffset() == 2,
             "scrollbar arrow moves one row and repeats while held");
  pointer(window::Input::kButton, centerX, bar.up.y + bar.up.height / 2);
  test.check(!screen.repeating() && !screen.repeat(), "releasing the arrow stops repeat");
  screen.scrollView(INT64_MIN);
  bar = screen.scrollBar();
  pointer(window::Input::kButton, centerX, bar.channel.y, 1);
  auto pageOffset = std::min(screen.scrollbackRows(), screen.rows() - 1);
  test.check(screen.viewOffset() == pageOffset,
             "scrollbar channel moves a page with one row overlap");
  pointer(window::Input::kButton, centerX, bar.channel.y);
  bar = screen.scrollBar();
  pointer(window::Input::kButton, centerX, bar.thumb.y + bar.thumb.height / 2, 1);
  pointer(window::Input::kMotion, centerX, -100);
  test.check(screen.viewOffset() == screen.scrollbackRows(),
             "dragging the thumb reaches oldest history");
  pointer(window::Input::kMotion, centerX, 1000);
  test.check(screen.viewOffset() == 0, "dragging the thumb reaches live output");
  pointer(window::Input::kReset, 0, 0);
  pointer(window::Input::kMotion, centerX, -100);
  test.check(screen.viewOffset() == 0, "input reset cancels the scrollbar drag");
  pointer(window::Input::kButton, centerX, bar.up.y + bar.up.height / 2, 1);
  pointer(window::Input::kMotion, 0, 0);
  test.check(!screen.repeat(), "arrow repeat pauses outside its button");
  pointer(window::Input::kUnfocused, 0, 0);
  test.check(!screen.repeating(), "focus loss cancels a held scrollbar button");
  screen.scrollView(INT64_MIN);

  // Shrinking past the cursor archives the displaced top rows and keeps a browsed row anchored.
  screen.scrollView(2);
  auto beforeResize = screen.scrollbackRows();
  auto oldRows = screen.rows();
  test.service.reconfigure(120, screen.cellHeight() * (oldRows - 1), 120);
  test.check(co_await test.window.reconfigured() && screen.resize(), "shrink the live grid");
  test.check(screen.scrollbackRows() == beforeResize + 1 && screen.viewOffset() == 3,
             "shrink archives a row without moving the historical top");
  test.check(reference.resize(), "resize the history reference");
  expected(beforeResize - 2);
  test.check(co_await reference.flush(), "paint resized history reference");
  history = test.pixels;
  test.check(co_await screen.show(true) && sameText(test.pixels, history),
             "resized history paints the retained cells");

  // Exceed the bound while browsing, then compare the oldest retained rows with a fresh drawing.
  for (uint32_t count = 0; count < terminal::Screen::kDefaultScrollback; ++count, ++next) {
    row(screen, next);
    endLine(screen);
  }
  test.check(screen.scrollbackRows() == terminal::Screen::kDefaultScrollback,
             "scrollback discards rows beyond its bound");
  screen.scrollView(INT64_MAX);
  expected(next - (screen.rows() - 1) - terminal::Screen::kDefaultScrollback);
  test.check(co_await reference.flush(), "paint bounded history reference");
  history = test.pixels;
  test.check(co_await screen.show(true) && sameText(test.pixels, history),
             "the oldest view contains the oldest retained rows");
  row(screen, next++);
  endLine(screen);
  expected(next - (screen.rows() - 1) - terminal::Screen::kDefaultScrollback);
  test.check(co_await reference.flush(), "paint expired history reference");
  history = test.pixels;
  test.check(co_await screen.show(true) && sameText(test.pixels, history),
             "the view advances when its oldest row expires");
  screen.scrollView(INT64_MIN);
  test.check(screen.viewOffset() == 0, "large negative scrolling clamps to live");

  test.hold = true;
  screen.scrollView(1);
  auto showing = screen.show(true);
  co_await test.submitted;
  screen.scrollView(2);
  test.check(co_await screen.show(true), "navigate history during presentation");
  test.present();
  co_await test.submitted;
  test.hold = false;
  test.present();
  test.check(co_await showing, "drain view changes made during presentation");
  history = test.pixels;
  test.check(screen.resize() && co_await screen.show(true) && test.pixels == history,
             "history navigation during presentation matches a complete redraw");
  test.executor.stop();
}

// Selecting with the pointer, and the text a copy takes. See services/terminal.md#copy-and-paste.
base::Task terminalSelectionTests(Harness &test) {
  test.service.reconfigure(120, 80, 120);
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach selection test window");
  // At 12 units, whatever the default, since the rows below are counted for that: five of them in
  // the 80-pixel window.
  auto font = ui::Appearance{}.monospace;
  font.size = 12;
  terminal::Screen screen;
  test.check(screen.attach(test.window, font), "allocate the selection test grid");
  if (!screen.valid()) {
    test.executor.stop();
    co_return;
  }
  terminal::Escape escape(screen);
  auto write = [&](std::string_view text) { writeTo(escape, text); };

  // The window is at unit scale, so logical units are pixels. `at` is a column boundary; `in` is a
  // cell's middle, which word and line selection go by.
  uint64_t now = 1000000;
  auto pointer = [&](window::Input kind, float x, uint32_t row, uint8_t action, bool extend) {
    window::Event event;
    event.kind = kind;
    event.x = static_cast<int32_t>(x);
    event.y = static_cast<int32_t>(row * screen.cellHeight() + screen.cellHeight() / 2);
    event.button = 1;
    event.buttonAction = action;
    screen.pointer(event, now, extend);
  };
  auto at = [&](uint32_t column) { return static_cast<float>(column * screen.cellWidth()); };
  auto in = [&](uint32_t column) { return at(column) + screen.cellWidth() / 2.0f; };
  auto drag = [&](float fromX, uint32_t fromRow, float toX, uint32_t toRow) {
    now += 1000000;
    pointer(window::Input::kButton, fromX, fromRow, 1, false);
    pointer(window::Input::kMotion, toX, toRow, 0, false);
    pointer(window::Input::kButton, toX, toRow, 0, false);
  };
  auto click = [&](float x, uint32_t row, unsigned times, bool extend = false) {
    now += 1000000;
    for (unsigned count = 0; count < times; ++count, now += 100000) {
      pointer(window::Input::kButton, x, row, 1, extend);
      pointer(window::Input::kButton, x, row, 0, extend);
    }
  };

  write("hello world\r\nsee a/b.txt, ok");
  test.check(co_await screen.show(false), "present text to select");
  auto unselected = test.pixels;
  drag(at(0), 0, at(5), 0);
  test.check(screen.selection() == "hello", "dragging selects the characters it passes");
  test.check(co_await screen.show(false) && test.pixels != unselected,
             "selected cells are drawn in the selection colors");
  drag(at(6), 0, at(3), 1);
  test.check(screen.selection() == "world\nsee",
             "a selection across rows breaks lines and leaves out trailing blanks");
  click(at(2), 0, 1);
  test.check(!screen.selecting() && screen.selection().empty(), "a click clears the selection");
  test.check(co_await screen.show(false) && test.pixels == unselected,
             "clearing the selection restores the cells' own colors");

  click(in(7), 0, 2);
  test.check(screen.selection() == "world", "a double click selects a word");
  click(in(6), 1, 2);
  test.check(screen.selection() == "a/b.txt", "a word includes the characters of a path");
  click(in(11), 1, 2);
  test.check(screen.selection() == ",", "punctuation is a word of its own");
  click(in(2), 0, 3);
  test.check(screen.selection() == "hello world", "a triple click selects the line");
  click(at(0), 0, 1);
  click(at(5), 0, 1, true);
  test.check(screen.selection() == "hello", "Shift extends from the press before it");

  // Output that changes the selected text ends the selection; rewriting the same text does not,
  // nor does scrolling it into history.
  drag(at(0), 0, at(5), 0);
  write("\33[1;1Hhello");
  test.check(screen.selection() == "hello", "rewriting the selected text keeps the selection");
  write("\33[1;1HJ");
  test.check(screen.selection().empty(), "changing the selected text clears the selection");
  write("\33[1;1Hhello\33[2;1H");
  drag(at(0), 0, at(5), 0);
  for (uint32_t row = 0; row < screen.rows(); ++row) {
    write("\r\n");
  }
  test.check(screen.scrollbackRows() > 0 && screen.selection() == "hello",
             "a selection follows its text into history");

  // Scrolling during a drag selects to what it brings under the pointer, without any motion.
  now += 1000000;
  pointer(window::Input::kButton, at(0), 0, 1, false);
  screen.wheel(static_cast<int32_t>(screen.scrollbackRows()) * 120);
  test.check(screen.viewOffset() > 0 && screen.selection().starts_with("hello world"),
             "scrolling during a drag extends the selection");
  pointer(window::Input::kButton, at(0), 0, 0, false);
  screen.scrollView(-static_cast<int64_t>(screen.viewOffset()));
  click(at(0), 0, 1);

  // A row filled to the edge runs on to the next: a line copies as one, however it wrapped.
  write("\33[2J\33[H");
  std::string wrapped(screen.columns() + 3, 'x');
  wrapped.back() = 'y';
  write(wrapped + "\r\nnext");
  click(in(1), 1, 3);
  test.check(screen.selection() == wrapped, "a wrapped line copies without a break");
  drag(at(0), 0, at(4), 2);
  test.check(screen.selection() == wrapped + "\nnext", "a break the program wrote is kept");

  // Neither end splits a wide character.
  write("\33[2J\33[H\xe6\x97\xa5"
        "a");
  drag(at(1), 0, at(3), 0);
  test.check(screen.selection() == "\xe6\x97\xa5"
                                   "a",
             "a selection takes all of a wide character");

  // Resizing ends a selection.
  drag(at(0), 0, at(3), 0);
  test.check(screen.resize() && !screen.selecting(), "laying out again clears the selection");

  // Commands a shell marks with OSC 133: jumping between their prompts, selecting what one wrote,
  // and its exit status, shown at the end of its command's row but never copied.
  write("\33[H\33[2J");
  auto run = [&](std::string_view command, std::string_view output, std::string_view status) {
    write("\33]133;A\7$ \33]133;B\7");
    write(command);
    write("\r\n\33]133;C\7");
    write(output);
    write("\33]133;D;");
    write(status);
    write("\7");
  };
  run("first", "one\r\ntwo\r\n", "0");
  run("second", "three\r\n", "3");
  write("\33]133;A\7$ \33]133;B\7");
  test.check(screen.selectOutput() && screen.selection() == "three",
             "with no prompt moved to, the last command's output is selected");
  test.check(screen.jumpPrompt(true),
             "a jump reaches the last command, not the prompt being typed");
  test.check(screen.selectOutput() && screen.selection() == "three",
             "the output selected is the jumped-to command's");
  test.check(screen.jumpPrompt(true) && screen.selectOutput() && screen.selection() == "one\ntwo",
             "a further jump reaches the command before it");
  test.check(!screen.jumpPrompt(true), "there is nothing older than the oldest command");
  test.check(screen.jumpPrompt(false) && screen.jumpPrompt(false) && !screen.jumpPrompt(false) &&
                 screen.viewOffset() == 0,
             "jumping past the newest command returns to live output");

  // The status, on the command's own row, changes pixels but not the text.
  test.check(co_await screen.show(false), "present commands with a status");
  auto withStatus = test.pixels;
  drag(at(0), 2, at(screen.columns()), 2);
  test.check(screen.selection() == "$ second", "the status is not part of the row's text");
  click(at(0), 2, 1);
  write("\33[3;1H\33]133;A\7\33]133;C\7");
  test.check(co_await screen.show(false) && test.pixels != withStatus,
             "a prompt redrawn over the row takes the finished command's status away");

  // The mark of a finished command is pressed for its menu, which goes by the command.
  auto forget = [&] {
    screen.setScrollback(0);
    screen.setScrollback(terminal::Screen::kDefaultScrollback);
    write("\33[H\33[2J");
  };
  forget();
  std::string lines;
  for (uint32_t line = 0; line < screen.rows() + 5; ++line) {
    lines += std::to_string(line) + "\r\n";
  }
  run("m", lines, "1;duration=2300");
  run("few", "x\r\n", "0");
  write("\33]133;A\7$ \33]133;B\7");
  auto end = screen.columns() - 2;
  click(in(end), screen.rows() - 3, 1);
  auto asked = screen.takeAskedMark();
  test.check(asked && !screen.takeAskedMark() && screen.typedFor(asked->command) == "few" &&
                 screen.outputOf(asked->command) == "x",
             "a press on a mark asks for the menu of its command");
  click(in(end - 2), screen.rows() - 3, 1);
  test.check(!screen.takeAskedMark(), "and beside it does not");

  // The command whose output is scrolled through is pinned to the top, over a row of it.
  test.check(co_await screen.show(false), "present the live view");
  screen.scrollView(2);
  test.check(co_await screen.show(false), "present a view of long output");
  auto offset = screen.viewOffset();
  click(at(0), 0, 1);
  test.check(screen.viewOffset() == screen.scrollbackRows() && screen.viewOffset() > offset,
             "a press on the pinned command goes to it");
  test.check(co_await screen.show(false), "present the command itself");
  click(in(end), 0, 1);
  asked = screen.takeAskedMark();
  test.check(asked && screen.typedFor(asked->command) == "m", "its mark is a menu's too");
  click(in(end - 6), 0, 1);
  test.check(screen.takeAskedMark().has_value(), "the time is part of the mark");
  screen.clearJump();
  screen.scrollView(-static_cast<int64_t>(screen.scrollbackRows()));
  test.check(screen.transcript().contains("\33]133;D;1;duration=2300\33\\"),
             "a transcript keeps how long a command took");

  // A click where a person is typing asks for the arrow keys that go there.
  auto typing = screen.rows() - 1;
  write("hello \xe6\x97\xa5"
        "a");
  click(at(4), typing, 1);
  test.check(screen.takeCursorMove() == -6, "a click in the prompt moves back by characters");
  write("\33[3G");
  click(at(end), typing, 1);
  test.check(screen.takeCursorMove() == 8, "and past the end, to the end");
  click(at(0), typing, 1);
  test.check(screen.takeCursorMove() == 0, "the prompt itself is where typing begins");
  drag(at(2), typing, at(4), typing);
  click(at(4), typing - 1, 1);
  test.check(screen.takeCursorMove() == 0, "selecting, and a click elsewhere, move nothing");
  write("\r\n\33]133;C\7");
  click(at(4), typing - 1, 1);
  test.check(screen.takeCursorMove() == 0, "nor does a click while a command runs");
  write("\33]133;D;0\7");

  // Clearing the screen leaves a command that began above it what it wrote there.
  forget();
  run("m", lines, "0");
  write("\33[H\33[2J");
  run("k", "y\r\n", "0");
  test.check(screen.jumpPrompt(true) && screen.jumpPrompt(true) && screen.selectOutput() &&
                 screen.selection().starts_with("0\n") && !screen.selection().contains("k"),
             "a command's output ends where the screen was cleared");
  screen.clearJump();
  screen.scrollView(-static_cast<int64_t>(screen.scrollbackRows()));

  // A command never run is not a stop, and erasing the screen forgets those on it. Those above it
  // in history are not erased, so this starts from none.
  forget();
  run("kept", "output\r\n", "0");
  write("\33]133;A\7$ \33]133;A\7$ \33]133;B\7");
  test.check(screen.jumpPrompt(true) && !screen.jumpPrompt(true),
             "prompts never run are not stops");
  screen.clearJump();
  write("\33[H\33[2J");
  test.check(!screen.selectOutput() && !screen.jumpPrompt(true),
             "erasing the screen forgets the commands on it");

  // What the window says of a command is by the name of what was typed.
  write("\33]133;A\7$ \33]133;B\7./build.sh --quick\r\n\33]133;C\7\33]9;4;1;40\7");
  auto status = screen.reports().status();
  test.check(status.state == window::StatusState::kWorking && status.line == "build.sh",
             "a command's status has the name of what was typed");

  // OSC 8 makes text a link: it is underlined, names its URI to the pointer, and Super+Shift+O
  // takes the URI rather than the text.
  write("\33[H\33[2J");
  write("plain");
  test.check(co_await screen.show(false), "present plain text");
  auto plain = test.pixels;
  write("\33[H\33[2J\33]8;;https://example/x\7plain\33]8;;\7 more");
  test.check(co_await screen.show(false) && test.pixels != plain, "a link is drawn differently");
  auto y = screen.cellHeight() / 2.0f;
  test.check(screen.linkAt(in(1), y) == "https://example/x" && screen.linkAt(in(7), y).empty(),
             "a link names its URI under the pointer and ends where it was ended");
  drag(at(0), 0, at(5), 0);
  test.check(screen.linkToOpen() == "https://example/x", "a selection of one link opens the link");
  drag(at(0), 0, at(10), 0);
  test.check(screen.linkToOpen().empty(), "a selection reaching past a link opens the text");
  click(at(0), 0, 1);
  // Many links, each used once and gone from the screen, leave room for more.
  for (unsigned index = 0; index < 20000; ++index) {
    write("\33]8;;https://example/");
    write(std::to_string(index));
    write("\7a\33]8;;\7\33[H");
  }
  test.check(screen.linkAt(in(0), y) == "https://example/19999",
             "links no cell uses are collected to make room for new ones");

  // What plain text names: labels to pick it by, what is under the pointer, and the places in files
  // a command wrote, from the folder a build said it had gone to.
  forget();
  screen.setDirectory("/Desktop");
  run("n",
      "ninja: Entering directory `out'\r\na/b.c:3: x\r\na/b.c:3:1: e\r\nhttp://x/y\r\n"
      "/c.h:9\r\ncdd547f\r\ncdd547f",
      "1");
  test.check(screen.startPicking() == 4 && screen.picking(),
             "each thing in view has a label, but not twice");
  test.check(co_await screen.show(false), "present labels");
  auto labeled = test.pixels;
  test.check(!screen.pick('z') && screen.picking(), "a letter of no label is ignored");
  auto picked = screen.pick('a');
  test.check(picked && !screen.picking() && picked->copied == "cdd547f" && picked->opened.empty(),
             "the last thing has the first label, and a commit cannot be opened");
  test.check(co_await screen.show(false) && test.pixels != labeled,
             "picking takes the labels away");
  (void)screen.startPicking();
  screen.stopPicking();
  test.check(!screen.picking() && !screen.pick('a'), "and so does giving up");
  auto under = screen.openableAt(in(3), screen.cellHeight() * 1.5f);
  test.check(under && under->opened == "http://x/y", "the pointer is over the URL text names");
  auto reference = screen.nextReference();
  test.check(reference && reference->opened == "a/b.c:3" && reference->folder == "/Desktop/out" &&
                 screen.selection() == "a/b.c:3",
             "the first place a command wrote is selected, from where the build went");
  reference = screen.nextReference();
  test.check(reference && reference->opened == "/c.h:9",
             "then the next, but not the same place again");
  reference = screen.nextReference();
  test.check(reference && reference->opened == "a/b.c:3", "and after the last, the first");
  screen.scrollView(-static_cast<int64_t>(screen.scrollbackRows()));

  // What a Terminal keeps to come back with writes the same again: text, colors, links and the
  // shell's marks, a line that wrapped as one line, and not the prompt the shell waits at.
  screen.setScrollback(0);
  screen.setScrollback(terminal::Screen::kDefaultScrollback);
  write("\33[0m\33[H\33[2J");
  std::string wide(screen.columns() + 3, 'w');
  run("kept",
      "\33[1;31mred\33[0m \33[2;4:3;58:5:9;38;2;1;2;3;44mown\33[0m "
      "\33]8;;https://example/k\7link\33]8;;\7\r\n",
      "3");
  run("wide", wide + "\r\n", "0");
  write("\33]133;A\7$ \33]133;B\7");
  test.check(screen.prompted() && screen.running().empty(), "a shell at its prompt runs nothing");
  auto transcript = screen.transcript();
  {
    terminal::Screen again;
    test.check(again.attach(test.window, ui::Appearance{}.monospace), "attach a second screen");
    terminal::Escape rewrite(again);
    writeTo(rewrite, transcript);
    test.check(again.transcript() == transcript, "a transcript writes the same text again");
    test.check(again.jumpPrompt(true) && again.selectOutput() && again.selection() == wide &&
                   again.jumpPrompt(true) && again.selectOutput() &&
                   again.selection() == "red own link" && !again.jumpPrompt(true),
               "a transcript keeps the shell's marks and leaves out the waiting prompt");
  }
  write("sleep 9\r\n\33]133;C\7");
  test.check(!screen.prompted() && screen.running() == "sleep 9",
             "a running command is known by what was typed");
  write("\33[?1049hover it");
  test.check(screen.transcript().starts_with(transcript) &&
                 screen.transcript().ends_with("\33]133;D\33\\"),
             "a transcript is of the screen beneath, its running command ended");
  write("\33[?1049l\33]133;D;0\7");
  test.check(screen.running().empty(), "a finished command no longer runs");

  // Finding text searches the scrollback and the screen, follows output, and leaves its current
  // match selected.
  screen.setScrollback(0);
  screen.setScrollback(terminal::Screen::kDefaultScrollback);
  write("\33[H\33[2J");
  write("alpha Beta alpha\r\ngamma\r\n");
  for (unsigned line = 0; line < screen.rows() + 5; ++line) {
    write("filler\r\n");
  }
  write("ALPHA\r\n");
  screen.find("alpha");
  test.check(screen.findStatus() == "1 of 3", "a search counts every match, from the newest");
  test.check(screen.selection() == "ALPHA", "the newest match in view is selected, ignoring case");
  test.check(screen.findNext(true) && screen.findStatus() == "2 of 3" &&
                 screen.selection() == "alpha" && screen.viewOffset() > 0,
             "moving older reaches into the scrollback and scrolls to it");
  test.check(screen.findNext(true) && screen.findNext(true) && screen.findStatus() == "1 of 3",
             "moving past the oldest match wraps to the newest");
  screen.find("Beta");
  test.check(screen.findStatus() == "1 of 1", "a capital makes the search exact");
  screen.find("beta");
  test.check(screen.findStatus() == "1 of 1", "lower case matches either case");
  screen.find("beta x");
  test.check(screen.findStatus() == "No matches", "text not there is reported");
  screen.find("alpha");
  write("alpha again\r\n");
  test.check(screen.findStatus().ends_with(" of 4"), "output is searched as it arrives");
  screen.scrollView(1);
  screen.scrollView(-1);
  screen.endFind();
  test.check(screen.findStatus().empty() && screen.selecting(),
             "ending the search leaves the match selected");
  click(at(0), 0, 1);

  // A match across a wrapped row, and one in a row that is erased.
  write("\33[H\33[2J");
  std::string wrappedRow(screen.columns() - 2, 'x');
  write(wrappedRow + "seam");
  screen.find("seam");
  test.check(screen.findStatus() == "1 of 1" && screen.selection() == "seam",
             "a match can cross a row that wrapped");
  write("\33[H\33[2J");
  test.check(screen.findStatus() == "No matches", "erased text is no longer found");
  screen.endFind();
  test.executor.stop();
}

// Tables commands describe, drawn among the text: sorting and choosing with the pointer, the
// command a button types, and what copying, finding, writing over and a restart make of one. See
// services/terminal.md#tables.
base::Task terminalTableTests(Harness &test) {
  test.service.reconfigure(480, 400, 120);
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach table test window");
  terminal::Screen screen;
  test.check(screen.attach(test.window, ui::Appearance{}.monospace),
             "allocate the table test grid");
  if (!screen.valid()) {
    test.executor.stop();
    co_return;
  }
  terminal::Escape escape(screen);
  auto write = [&](std::string_view text) { writeTo(escape, text); };
  description::Output output;
  output.table.columns = {{.key = "name", .title = "Name"},
                          {.key = "size", .title = "Size", .alignEnd = true, .numeric = true}};
  output.table.rows = {
      {.cells = {"beta file", "20 KB"}, .values = {{}, 20.0}, .identity = "beta file"},
      {.cells = {"alpha", "3 KB"}, .values = {{}, 3.0}, .identity = "alpha"},
      {.cells = {"gamma", "100 KB"}, .values = {{}, 100.0}, .identity = "gamma"}};
  output.table.count = 3;
  output.table.commands = {{.title = "Open", .command = "open", .path = true},
                           {.title = "End", .command = "kill"}};
  output.text = "beta file\nalpha\ngamma\n";
  output.directory = "/files";
  auto pieces = description::piecesOf(output, 7);
  auto describe = [&] {
    for (const auto &piece : pieces) {
      write(piece);
    }
  };

  // The header is on the second line, and each row on the next.
  uint64_t now = 1000000;
  auto press = [&](float x, uint32_t line, bool again = false) {
    now += again ? 100000 : 1000000;
    for (uint8_t action : {1, 0}) {
      window::Event event;
      event.kind = window::Input::kButton;
      event.x = static_cast<int32_t>(x);
      event.y = static_cast<int32_t>(line * screen.cellHeight() + screen.cellHeight() / 2);
      event.button = 1;
      event.buttonAction = action;
      event.time = now;
      screen.pointer(event, now, false);
    }
  };
  // Selects from past the end of one line, where there is no table, to the same place on another.
  auto copied = [&](uint32_t from, uint32_t to) {
    now += 1000000;
    auto at = [&](window::Input kind, uint32_t line, uint8_t action) {
      window::Event event;
      event.kind = kind;
      event.x = static_cast<int32_t>(screen.textWidth() - 2);
      event.y = static_cast<int32_t>(line * screen.cellHeight() + screen.cellHeight() / 2);
      event.button = 1;
      event.buttonAction = action;
      screen.pointer(event, now, false);
    };
    at(window::Input::kButton, from, 1);
    at(window::Input::kMotion, to, 0);
    at(window::Input::kButton, to, 0);
    return screen.selection();
  };

  write("\33]133;A\7$ \33]133;B\7");
  write("ls\r\n\33]133;C\7");
  test.check(co_await screen.show(false), "present text before a table");
  auto before = test.pixels;
  describe();
  write("after\r\n\33]133;D;0\7");
  test.check(co_await screen.show(false) && test.pixels != before, "a table is drawn");
  test.check(copied(0, 12).starts_with("\nbeta file\nalpha\ngamma\nafter"),
             "a table is copied as its text");

  // A button types nothing until a shell waits at its prompt.
  press(20, 2);
  press(20, 2, true);
  test.check(screen.takeTyped().empty(), "a row opens nothing while a command runs");
  write("\33]133;A\7$ \33]133;B\7");
  test.check(screen.typedAtPrompt().empty(), "nothing is typed at a new prompt");
  // On another row first, or the next presses would go on from the last two.
  press(20, 4);
  press(20, 2);
  press(20, 2, true);
  test.check(screen.takeTyped() == "open '/files/beta file'",
             "a second press types the first command, its path whole");
  write("\33]7;file:///files\7");
  press(20, 3);
  press(20, 3, true);
  test.check(screen.takeTyped() == "open alpha", "a path is as written where the shell is there");
  test.check(screen.takeTyped().empty(), "a command is typed once");

  // A press on a header sorts, and the row chosen moves with the order.
  test.check(co_await screen.show(false), "present the row chosen");
  auto chosen = test.pixels;
  press(20, 1);
  test.check(co_await screen.show(false) && test.pixels != chosen, "a header sorts the rows");
  press(20, 2);
  press(20, 2, true);
  test.check(screen.takeTyped() == "open alpha", "the rows are in the new order");

  // Finding takes a row at a time.
  screen.find("gam");
  test.check(screen.findStatus() == "1 of 1", "text in a table is found");
  screen.endFind();

  // A restart keeps it, but not what is said of something other than a file.
  auto kept = screen.transcript();
  {
    terminal::Screen again;
    test.check(again.attach(test.window, ui::Appearance{}.monospace), "attach a second screen");
    terminal::Escape rewrite(again);
    writeTo(rewrite, kept);
    test.check(kept.find("\33_") != std::string::npos && again.transcript() == kept &&
                   again.jumpPrompt(true) && again.selectOutput() &&
                   again.selection() == "beta file\nalpha\ngamma\nafter",
               "a transcript writes a table again");
  }

  // Lines wrapped again around a table leave it whole, among the same ones.
  auto widened = test.window.configuration().width;
  for (uint32_t width : {300u, 200u, widened}) {
    test.service.reconfigure(width, 400, 120);
    test.check(co_await test.window.reconfigured() && screen.resize() &&
                   screen.transcript() == kept && screen.jumpPrompt(true) &&
                   screen.selectOutput() && screen.selection() == "beta file\nalpha\ngamma\nafter",
               "a table stays whole as the lines around it wrap");
    screen.clearJump();
    screen.clearSelection();
  }

  // What writes over a table's rows takes them, and the rest stays while any does.
  write("\33[4;1Hover");
  test.check(copied(0, 12).starts_with("\nbeta file\nalpha\ngamma\nover\n"),
             "writing over a table ends it there");
  write("\33[H\33[2J");
  test.check(screen.transcript().find("\33_") == std::string::npos,
             "erasing the screen takes the tables on it");

  // What is not a table a command could have written is not shown.
  write("\33_describe;7;last;AAAA\33\\\33_describe;7;last;*\33\\\33_other\33\\");
  test.check(co_await screen.show(false) && screen.transcript().find("\33_") == std::string::npos,
             "a table that cannot be read is dropped");
  auto wrong = output;
  wrong.table.commands.front().command = "open\n";
  test.check(description::piecesOf(wrong, 7).empty(), "a command that would run is refused");

  // Text in place of tables, by the setting.
  screen.setTables(false);
  write("\33[H\33[2J");
  describe();
  write("\33]133;A\7$ \33]133;B\7");
  test.check(screen.transcript().ends_with("beta file\nalpha\ngamma\n"),
             "a table is its text where they are not drawn");
  test.executor.stop();
}

// What full-screen programs do to the Terminal's cells, read back as the text a copy of the whole
// screen takes. See services/terminal.md#screen-operations.
base::Task terminalEditingTests(Harness &test) {
  test.service.reconfigure(120, 80, 120);
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach editing test window");
  auto font = ui::Appearance{}.monospace;
  font.size = 12;
  terminal::Screen screen;
  test.check(screen.attach(test.window, font), "allocate the editing test grid");
  // The text below is written for at least this much.
  if (!screen.valid() || screen.rows() < 5 || screen.columns() < 12) {
    test.check(false, "the editing test grid is large enough");
    test.executor.stop();
    co_return;
  }
  terminal::Escape escape(screen);
  auto write = [&](std::string_view text) { writeTo(escape, text); };

  // Every row's text, without the rows past the last that has any.
  auto contents = [&] {
    auto pointer = [&](window::Input kind, uint32_t column, uint32_t row, uint8_t action) {
      window::Event event;
      event.kind = kind;
      event.x = static_cast<int32_t>(column * screen.cellWidth());
      event.y = static_cast<int32_t>(row * screen.cellHeight() + screen.cellHeight() / 2);
      event.button = 1;
      event.buttonAction = action;
      screen.pointer(event, 0, false);
    };
    pointer(window::Input::kButton, 0, 0, 1);
    pointer(window::Input::kMotion, screen.columns(), screen.rows() - 1, 0);
    pointer(window::Input::kButton, screen.columns(), screen.rows() - 1, 0);
    auto text = screen.selection();
    screen.clearSelection();
    return text.erase(text.find_last_not_of('\n') + 1);
  };
  auto holds = [&](std::string_view sequence, std::string_view expected, const char *what) {
    write(sequence);
    auto text = contents();
    if (text != expected) {
      base::logError("The Terminal held \"%s\".", text.c_str());
    }
    test.check(text == expected, what);
  };

  auto history = screen.scrollbackRows();
  holds("\33[H\33[2Jone\r\ntwo\r\nthree\r\nfour\r\nfive\33[2;4r\33[4;1H\n",
        "one\nthree\nfour\n\nfive", "a line break at the bottom margin scrolls what is between");
  holds("\33[2;1H\33[L", "one\n\nthree\nfour\nfive", "inserting a line moves those below it down");
  holds("\33[2M", "one\nfour\n\n\nfive", "deleting lines moves those below them up");
  holds("\33[2;1H\33M", "one\n\nfour\n\nfive", "going up at the top margin scrolls down");
  holds("\33[S", "one\nfour\n\n\nfive", "scrolling leaves what is outside the margins");
  holds("\33[5;1H\33[L\33[M", "one\nfour\n\n\nfive",
        "lines are not inserted or deleted outside the margins");
  holds("\33[2;2H\33[9AX\33[5;3H\33[9AY\33[H\33[9BZ", "one\nfXYr\n\nZ\nfive",
        "moving up or down stops at a margin, from past the other one too");
  test.check(screen.scrollbackRows() == history,
             "rows scrolled out from between margins are not remembered");
  holds("\33[1;4r\33[4;1H\nlast", "fXYr\n\nZ\nlast\nfive", "rows kept at the bottom stay there");
  test.check(screen.scrollbackRows() == history + 1,
             "a row that leaves the top of the screen is remembered");
  write("\33[r");

  holds("\33[H\33[2Jabcdef\33[3G\33[2@", "ab  cdef", "inserting cells moves the rest along");
  holds("\33[P", "ab cdef", "deleting a cell moves the rest back");
  holds("\33[2X", "ab  def", "erasing cells moves nothing");
  holds("\33[H\33[2J\xe6\x97\xa5"
        "a\33[G\33[@",
        " \xe6\x97\xa5"
        "a",
        "a wide character moves whole");
  holds("\33[H\33[2Jx\xe6\x97\xa5"
        "a\33[3G\33[P",
        "x a", "deleting half a wide character blanks the rest of it");
  holds("\33[H\33[2Jac\33[2G\33[4hb\33[4l", "abc", "insert mode moves what follows along");
  holds("\33[H\33[2Jabcdefghij\r\tX\33[ZY", "abcdefghYj", "a tab moves without erasing");
  std::string across(screen.columns(), 'x');
  holds("\33[H\33[2J\33[?7l" + across + "yz\33[?7h", across.substr(1) + "z",
        "without wrapping, the last column is written over");

  // Styles, each against the same text drawn plainly, and reverse against the exchanged colors.
  auto drawn = [&](std::string_view text) -> base::Async<std::vector<uint32_t>> {
    write("\33[0m\33[H\33[2J");
    write(text);
    write("\33[0m");
    co_await screen.show(false);
    co_return test.pixels;
  };
  auto plain = co_await drawn("Style");
  std::vector<std::vector<uint32_t>> styled = {plain};
  for (auto style : {"2", "3", "4", "4:2", "4:3", "4:4", "4:5", "4;58:5:9", "7", "9"}) {
    auto pixels = co_await drawn("\33[" + std::string(style) + "mStyle");
    test.check(std::ranges::find(styled, pixels) == styled.end(),
               "each style changes how text is drawn");
    styled.push_back(std::move(pixels));
  }
  test.check(co_await drawn("\33[1;2;3;4:3;58;5;9;7;9m\33[22;23;24;27;29mStyle") == plain,
             "a style cleared leaves text as it was");
  test.check(co_await drawn("\33[7mStyle") ==
                 co_await drawn("\33[38;2;0;0;0;48;2;200;200;200mStyle"),
             "reverse text exchanges its colors, the defaults included");

  // A program's own screen begins blank, scrolls without history, and gives back what was there.
  write("\33[H\33[2Jbefore\r\nprompt");
  test.check(co_await screen.show(true), "present the screen a program leaves");
  auto left = test.pixels;
  history = screen.scrollbackRows();
  holds("\33[?1049h", "", "a program's own screen begins blank");
  test.check(screen.alternate() && screen.scrollbackRows() == 0,
             "a program's own screen has no scrollback");
  for (uint32_t row = 0; row < screen.rows() + 3; ++row) {
    write("filler\r\n");
  }
  screen.find("before");
  test.check(screen.findStatus() == "No matches", "what was left is not found on it");
  screen.endFind();
  test.check(screen.scrollbackRows() == 0, "what scrolls off a program's own screen is gone");
  holds("\33[?1049l", "before\nprompt", "leaving a program's own screen gives back the one before");
  test.check(!screen.alternate() && screen.scrollbackRows() == history &&
                 co_await screen.show(true) && test.pixels == left,
             "with its history, its cursor and every pixel");
  holds("\33[?1049h\33[Hx\33[?1049l!", "before\nprompt!", "and goes on where it was");

  // The window may change size meanwhile, down to fewer rows than the cursor is at.
  write("\33[H\33[2J");
  for (uint32_t row = 0; row + 1 < screen.rows(); ++row) {
    write("row\r\n");
  }
  write("last");
  auto larger = font;
  larger.size *= 2;
  write("\33[?1049h");
  test.check(screen.restyle(larger), "lay out a program's own screen again");
  write("\33[?1049l");
  test.check(contents().ends_with("last"), "a smaller screen given back keeps its cursor's row");
  test.check(screen.restyle(font), "lay out the first screen again");

  // A hidden cursor is not shown, whoever asks, until the program shows it.
  write("\33[H\33[2Jx");
  test.check(co_await screen.show(false), "present without the cursor");
  auto hidden = test.pixels;
  write("\33[?25l");
  test.check(co_await screen.show(true) && test.pixels == hidden, "a hidden cursor is not shown");
  write("\33[?25h");
  test.check(co_await screen.show(true) && test.pixels != hidden, "a cursor shown again is");

  // The pointer as the program is told of it: buttons, drags and the wheel, in either form, with
  // Shift and older output left to the Terminal. See services/terminal.md#mouse-reporting.
  terminal::Screen::Modifiers modifiers;
  auto told = [&](window::Input kind, uint32_t column, uint32_t row, uint16_t button,
                  uint8_t action, int32_t scroll = 0) -> std::string {
    window::Event event;
    event.kind = kind;
    event.x = static_cast<int32_t>(column * screen.cellWidth() + screen.cellWidth() / 2);
    event.y = static_cast<int32_t>(row * screen.cellHeight() + screen.cellHeight() / 2);
    event.button = button;
    event.buttonAction = action;
    event.scrollVertical = scroll;
    std::string report;
    return screen.reportPointer(event, modifiers, report) ? report : "own";
  };
  using window::Input;
  test.check(told(Input::kButton, 1, 1, 1, 1) == "own",
             "the pointer is the Terminal's to begin with");
  write("\33[?1000h");
  test.check(told(Input::kButton, 1, 2, 1, 1) == "\33[M \"#" &&
                 told(Input::kMotion, 2, 2, 0, 0).empty() &&
                 told(Input::kButton, 2, 2, 1, 0) == "\33[M###",
             "a press and its release are told in characters");
  write("\33[?1002;1006h");
  test.check(told(Input::kMotion, 1, 1, 0, 0).empty() &&
                 told(Input::kButton, 1, 1, 2, 1) == "\33[<2;2;2M" &&
                 told(Input::kMotion, 1, 1, 0, 0).empty() &&
                 told(Input::kMotion, 3, 1, 0, 0) == "\33[<34;4;2M",
             "a drag is told a cell at a time");
  modifiers.shift = true;
  test.check(told(Input::kButton, 3, 1, 2, 0) == "\33[<6;4;2m" &&
                 told(Input::kButton, 3, 1, 1, 1) == "own" &&
                 told(Input::kScroll, 3, 1, 0, 0, 120) == "own",
             "Shift takes the pointer back, but for a drag the program has");
  modifiers = {.control = true};
  test.check(told(Input::kScroll, 0, 0, 0, 0, 80).empty() &&
                 told(Input::kScroll, 0, 0, 0, 0, 80) == "\33[<80;1;1M" &&
                 told(Input::kScroll, 0, 0, 0, 0, -280) == "\33[<81;1;1M\33[<81;1;1M",
             "the wheel is told a notch at a time");
  modifiers = {};
  write("\33[?1003h");
  test.check(told(Input::kMotion, 4, 1, 0, 0) == "\33[<35;5;2M", "all motion is told");
  history = screen.scrollbackRows();
  if (history) {
    screen.scrollView(1);
    test.check(told(Input::kButton, 1, 1, 1, 1) == "own", "older output is the Terminal's");
    screen.scrollView(-1);
  }

  // Each screen has its own keyboard flags, and what a command leaves on goes as the shell says it
  // ended.
  write("\33[>1u\33[?1049h");
  auto apart = screen.keyboard();
  write("\33[>3u\33[?1049l");
  test.check(apart == 0 && screen.keyboard() == 1, "a program's own screen has flags of its own");
  write("\33[H\33[2J\33]133;A\7$ \33]133;B\7ssh\r\n\33]133;C\7\33[?1003h\33]133;D;1\7");
  test.check(told(Input::kButton, 1, 1, 1, 1) == "own" && !screen.keyboard(),
             "a command that ends gives the mouse and the keyboard back");
  write("\33[H\33[2Jx\33[?1000;1002;1003;1006l");

  // The cursor takes the shape asked for.
  std::vector<std::vector<uint32_t>> shapes = {hidden};
  for (auto shape : {"\33[2 q", "\33[4 q", "\33[6 q"}) {
    write(shape);
    test.check(co_await screen.show(true) && std::ranges::find(shapes, test.pixels) == shapes.end(),
               "each cursor shape is drawn");
    shapes.push_back(test.pixels);
  }
  write("\33[ q");
  test.check(co_await screen.show(true) && test.pixels == shapes[1], "the first shape is a block");

  // What a program holds is not shown until it says so, whoever asks, and all at once.
  write("\33[?2026hy");
  test.check(screen.heldUntil() > terminal::monotonicMicroseconds() && co_await screen.show(true) &&
                 test.pixels == shapes[1],
             "what a program holds is not shown");
  write("z\33[?2026l");
  test.check(!screen.heldUntil() && co_await screen.show(true) && test.pixels != shapes[1] &&
                 contents() == "xyz",
             "what a program held is shown once it is whole");

  // A program is told the scheme as it changes, once it has asked to be.
  terminal::Screen::Scheme light = {.foreground = 0x101010, .background = 0xf0f0f0};
  auto dark = screen.scheme();
  screen.setScheme(light);
  test.check(screen.takeAnswer().empty(), "a program that did not ask is not told of a scheme");
  write("\33[?2031h");
  screen.setScheme(dark);
  screen.setScheme(light);
  write("\33]11;?\7");
  test.check(screen.takeAnswer() == "\33[?997;1n\33[?997;2n\33]11;rgb:f0f0/f0f0/f0f0\7",
             "a program is told of a scheme, and what its colors are");
  screen.setScheme(dark);

  // A newline alone keeps its column, as one from a program whose output is not processed.
  std::string_view unprocessed = "\33[H\33[2Jab\ncd";
  escape.write(unprocessed.data(), unprocessed.size());
  test.check(contents() == "ab\n  cd", "a newline alone keeps the column");

  // A reset undoes all of it.
  holds("\33[?1049h\33[?25l\33[2;3r\33[4h\33[7m\33cabc\33[Gd", "dbc",
        "a reset gives back the first screen, blank, without modes");
  test.check(!screen.alternate(), "a reset leaves a program's own screen");
  test.check(!screen.leftNothing(), "text is something to read");
  screen.setScrollback(0);
  write("\33[H\33[2J");
  test.check(screen.leftNothing(), "a program with a screen of its own can leave nothing to read");
  test.executor.stop();
}

// What a change of width makes of the text: lines wrapped again, and everything that refers to a
// place in them. See services/terminal.md#reflow.
base::Task terminalReflowTests(Harness &test) {
  test.service.reconfigure(400, 100, 120);
  test.check(co_await test.window.attach(std::move(test.libraryPair.second)),
             "attach reflow test window");
  auto font = ui::Appearance{}.monospace;
  font.size = 12;
  terminal::Screen screen;
  test.check(screen.attach(test.window, font), "allocate the reflow test grid");
  if (!screen.valid()) {
    test.executor.stop();
    co_return;
  }
  terminal::Escape escape(screen);
  auto write = [&](std::string_view text) { writeTo(escape, text); };
  auto sized = [&](uint32_t columns, uint32_t rows) -> base::Async<bool> {
    test.service.reconfigure(
        columns * screen.cellWidth() +
            window::pixelsFor(static_cast<uint32_t>(ui::ScrollBar::kWidth), window::kUnitScale),
        rows * screen.cellHeight(), window::kUnitScale);
    auto changed = co_await test.window.reconfigured();
    co_return changed &&screen.resize() && screen.columns() == columns &&screen.rows() == rows;
  };
  // The text of one row in view, and of them all with a bar between.
  auto rowText = [&](uint32_t row) {
    auto pointer = [&](window::Input kind, uint32_t column, uint8_t action) {
      window::Event event;
      event.kind = kind;
      event.x = static_cast<int32_t>(column * screen.cellWidth());
      event.y = static_cast<int32_t>(row * screen.cellHeight() + screen.cellHeight() / 2);
      event.button = 1;
      event.buttonAction = action;
      screen.pointer(event, 0, false);
    };
    pointer(window::Input::kButton, 0, 1);
    pointer(window::Input::kMotion, screen.columns(), 0);
    pointer(window::Input::kButton, screen.columns(), 0);
    auto text = screen.selection();
    screen.clearSelection();
    return text;
  };
  auto shows = [&](std::string_view expected, const char *what) {
    std::string text;
    for (uint32_t row = 0; row < screen.rows(); ++row) {
      text += (row ? "|" : "") + rowText(row);
    }
    if (text != expected) {
      base::logError("The Terminal showed \"%s\".", text.c_str());
    }
    test.check(text == expected, what);
  };
  auto cleared = [&] {
    write("\33c");
    screen.setScrollback(0);
    screen.setScrollback(terminal::Screen::kDefaultScrollback);
  };

  test.check(co_await sized(20, 6), "lay out the reflow test grid");
  write("abcdefghijklmnopqrstuvwxyz\r\nshort\r\n> ");
  shows("abcdefghijklmnopqrst|uvwxyz|short|>||", "a long line wraps");
  test.check(co_await screen.show(true), "present text before it is wrapped again");
  auto before = test.pixels;
  test.check(co_await sized(10, 6), "narrow the window");
  shows("abcdefghij|klmnopqrst|uvwxyz|short|>|", "a narrower window wraps lines sooner");
  test.check(co_await sized(40, 6), "widen the window");
  shows("abcdefghijklmnopqrstuvwxyz|short|>|||", "a wider window joins what wrapped");
  test.check(co_await sized(20, 6) && co_await screen.show(true) && test.pixels == before,
             "the first width gives back every pixel, and the cursor");
  test.check(co_await sized(5, 9), "narrow the window past the cursor's line");
  write("abcd");
  shows("abcde|fghij|klmno|pqrst|uvwxy|z|short|> abc|d", "writing goes on where it was");
  test.check(co_await sized(6, 9), "make a line exactly fill its row");
  write("e");
  test.check(co_await sized(20, 6), "widen the window again");
  shows("abcdefghijklmnopqrst|uvwxyz|short|> abcde||", "a line that filled its row goes on");

  // A screen that was full stays so, to its end, and what it had no room for comes back.
  cleared();
  for (auto line : {"one", "two", "three", "four", "five", "six", "seven"}) {
    write(std::string(line) + " and some more\r\n");
  }
  write("end");
  test.check(screen.scrollbackRows() == 2 && co_await screen.show(true), "fill the screen");
  before = test.pixels;
  test.check(co_await sized(10, 6) && screen.scrollbackRows() == 9, "rows too many go to history");
  shows("ome more|six and so|me more|seven and |some more|end", "a full screen keeps its end");
  test.check(co_await sized(20, 6) && screen.scrollbackRows() == 2 && co_await screen.show(true) &&
                 test.pixels == before,
             "rows come back from history as there is room");
  test.check(co_await sized(20, 3) && screen.scrollbackRows() == 5 && co_await sized(20, 6) &&
                 screen.scrollbackRows() == 2 && co_await screen.show(true) &&
                 test.pixels == before,
             "and as the window grows taller");

  // A cleared screen gets back what went from it, and nothing from before.
  write("\33[H\33[2Janother line of text\r\nend");
  test.check(co_await sized(8, 2) && co_await sized(20, 6), "make a cleared screen smaller");
  shows("another line of text|end||||", "nothing from before the screen was cleared comes back");
  for (auto line : {"one", "two", "three", "four", "five", "six", "seven"}) {
    write((line == std::string_view("one") ? "\33c" : "") + std::string(line) +
          " and some more\r\n");
  }
  write("end");

  // A view of the scrollback keeps the row at its top.
  test.check(co_await sized(20, 2), "make room for scrollback");
  screen.scrollView(4);
  test.check(rowText(0) == "three and some more", "view the scrollback");
  test.check(co_await sized(12, 2) && rowText(0) == "three and so" && co_await sized(30, 2) &&
                 rowText(0) == "three and some more",
             "a view of the scrollback stays where it was");
  screen.scrollView(INT64_MIN);
  test.check(co_await sized(20, 6), "leave the scrollback");

  // A wide character that does not fit at the end of a row leaves a cell that is not text.
  cleared();
  write("abc\xe6\x97\xa5\xe6\x97\xa5x\r\n");
  test.check(co_await sized(4, 6), "narrow the window onto wide characters");
  shows("abc|\xe6\x97\xa5\xe6\x97\xa5|x|||", "a wide character is not split");
  screen.find("c\xe6\x97\xa5");
  test.check(screen.findStatus() == "1 of 1", "text is found across where one did not fit");
  screen.endFind();
  screen.clearSelection();
  test.check(co_await sized(20, 6), "widen the window from wide characters");
  shows("abc\xe6\x97\xa5\xe6\x97\xa5x|||||", "the cell it left goes");
  write("\33[1;18H\xe6\x97\xa5\xe6\x97\xa5");
  test.check(co_await sized(30, 6), "widen the window from one written past the edge");
  test.check(rowText(0).ends_with("\xe6\x97\xa5\xe6\x97\xa5"), "and as text is written");

  // A row colored to its edge is one row at any width.
  cleared();
  write("\33[44mbar\33[K\33[0m\r\nnext");
  test.check(co_await sized(12, 6), "narrow a row with a background");
  shows("bar|next||||", "a background does not wrap");
  test.check(co_await sized(24, 6) && co_await screen.show(false), "widen it");
  before = test.pixels;
  cleared();
  write("\33[44mbar\33[K\33[0m\r\nnext");
  test.check(co_await screen.show(false) && test.pixels == before, "a background reaches the edge");

  // Whatever the widths on the way, the text is the same, with its colors and links.
  cleared();
  std::string mixed;
  for (unsigned line = 0; line < 40; ++line) {
    mixed += "\33[3" + std::to_string(line % 8) + "m" + std::to_string(line) + "\33[0m ";
    for (unsigned word = 0; word < (line * 7) % 23; ++word) {
      mixed += word % 5 == 3 ? "\xe6\x97\xa5\xe6\x9c\xac "
               : word % 5 == 1
                   ? "\33]8;;https://example/" + std::to_string(word) + "\7e\xcc\x81t\33]8;;\7 "
                   : "word ";
    }
    mixed += "\r\n";
  }
  write(mixed);
  auto text = screen.transcript();
  auto laid = true;
  for (uint32_t columns : {23u, 7u, 1u, 2u, 3u, 60u, 41u, 5u, 24u}) {
    laid = co_await sized(columns, columns % 5 + 2) && laid;
  }
  test.check(laid && screen.transcript() == text, "text is the same through any widths");

  // Commands stay where their text goes. The prompt waited at is left on its rows for the shell to
  // write again, from as many rows up as it was: here one, as zsh does.
  cleared();
  test.check(co_await sized(20, 6), "lay out the grid for commands");
  auto prompt = [&] { write("\33]133;A\7dir % \33]133;B\7"); };
  prompt();
  write("print some long words\r\n\33]133;C\7some long words, twice over\r\n\33]133;D;0\7");
  prompt();
  write("a command being typed");
  test.check(co_await sized(12, 9), "narrow the window at a prompt");
  test.check(rowText(6) == "dir % a comm" && rowText(7) == "g typed",
             "the prompt waited at stays on its rows");
  write("\33[A\r\33[J");
  prompt();
  write("a command being typed");
  shows("dir % print |some long wo|rds|some long wo|rds, twice o|ver|dir % a comm|and being ty|ped",
        "a shell writes its prompt again in place");
  test.check(screen.jumpPrompt(true) && screen.selectOutput() &&
                 screen.selection() == "some long words, twice over",
             "a command's output is selected where it went");
  screen.clearSelection();
  screen.clearJump();
  test.check(co_await sized(40, 9), "widen the window at a prompt");
  write("\33[A\33[A\r\33[J");
  prompt();
  shows("dir % print some long words|some long words, twice over|dir %||||||",
        "and again where it is wider");

  // One that takes fewer rows when it is written again leaves room, which the next size fills.
  cleared();
  test.check(co_await sized(20, 6), "lay out the grid for a prompt at the end of the screen");
  for (auto line : {"one", "two", "three", "four", "five"}) {
    write(std::string(line) + "\r\n");
  }
  prompt();
  write("a command being typed");
  test.check(co_await sized(40, 6), "widen the window at the end of the screen");
  write("\33[A\r\33[J");
  prompt();
  write("a command being typed");
  shows("two|three|four|five|dir % a command being typed|", "a shorter prompt leaves a row");
  test.check(co_await sized(41, 6), "widen the window once more");
  shows("one|two|three|four|five|dir % a command being typed", "and a row comes back for it");

  // zsh fills the row output left off on to get to a new one, which the prompt is no part of.
  cleared();
  test.check(co_await sized(20, 6), "lay out the grid for output that ends no line");
  write("\33]133;A\7$ \33]133;B\7x\r\n\33]133;C\7part%" + std::string(18, ' ') +
        "\r \r\33]133;D;0\7");
  prompt();
  write("\r\n\33]133;C\7");
  test.check(co_await sized(80, 6), "widen the window after output that ended no line");
  shows("$ x|part%|dir %|||", "a prompt is not joined to the row above");

  // A program's own screen is cut, and the one beneath wraps when it is given back.
  test.check(co_await sized(20, 6), "lay out the grid for a program's own screen");
  cleared();
  write("abcdefghijklmnopqrstuvwxyz\33[?1049h\33[Habcdefghijklmnop");
  test.check(co_await sized(10, 6), "narrow a program's own screen");
  shows("abcdefghij|||||", "a program's own screen is cut");
  write("\33[?1049l!");
  shows("abcdefghij|klmnopqrst|uvwxyz!|||", "the screen beneath wraps for the new width");
  test.executor.stop();
}

base::Task demoTests(Harness &test, demo::Application &application) {
  test.service.reconfigure(320, 260, 150);
  test.hold = true;
  test.executor.spawn(application.start(std::move(test.libraryPair.second)));
  co_await test.submitted;
  compositor::Event space;
  space.kind = compositor::Input::kKey;
  space.code = static_cast<uint16_t>(::Key::SPACE);
  space.action = static_cast<uint8_t>(::KeyAction::PRESS);
  test.service.post(space);
  test.present();
  // The pause changes the status text and schedules one final image.
  co_await test.submitted;
  test.present();
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(100000));
  (void)co_await base::Awaitable(test.executor, timer.handle());
  auto paused = application.frames();
  test.check(paused == 2, "pause produces a final status image and then stops drawing");
  timer.setAfter(std::chrono::microseconds(100000));
  (void)co_await base::Awaitable(test.executor, timer.handle());
  test.check(application.frames() == paused && !test.submitted.signaled,
             "paused event loop submits no periodic frames");

  test.service.reconfigure(321, 261, 180);
  co_await test.submitted;
  test.present();
  timer.setAfter(std::chrono::microseconds(50000));
  (void)co_await base::Awaitable(test.executor, timer.handle());
  test.check(application.frames() == paused + 1, "resize redraws a paused window once");

  test.service.post(space);
  co_await test.submitted;
  test.check(application.frames() == paused + 1, "resume waits for presentation completion");
  compositor::Event close;
  close.kind = compositor::Input::kClose;
  test.service.post(close);
  // Application shutdown stops the shared executor; the caller drains it with
  // the application and the pending presentation context still alive.
}

template <typename Predicate> base::Async<bool> eventually(Harness &test, Predicate ready) {
  auto timer = base::Timer::create();
  for (unsigned attempt = 0; attempt < 100; ++attempt) {
    if (ready()) {
      co_return true;
    }
    timer.setAfter(std::chrono::microseconds(20000));
    (void)co_await base::Awaitable(test.executor, timer.handle());
  }
  co_return ready();
}

// The presentation test builds its own schema tree under /Home and declares only the fields it
// edits, so it runs without depending on the installed assets and without writing to the user's own
// settings. The paths exercise the same domain mapping the product uses.
bool writeFile(const std::string &path, std::string_view text) {
  for (size_t position = path.find('/', 1); position != std::string::npos;
       position = path.find('/', position + 1)) {
    ::mkdir(path.substr(0, position).c_str(), 0700);
  }
  const int descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (descriptor < 0) {
    return false;
  }
  const bool written =
      ::write(descriptor, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  return ::close(descriptor) == 0 && written;
}

// Leaves nothing behind on the user volume, which keeps its state across runs.
void removeSettingsTree(const std::string &root) {
  for (const char *leaf : {"/System/Apps/Example.schema.json", "/State/Example/Settings.json"}) {
    ::unlink((root + leaf).c_str());
  }
  for (const char *leaf : {"/System/Apps", "/System", "/State/Example", "/State", ""}) {
    ::rmdir((root + leaf).c_str());
  }
}

settings::Registry settingsRegistry(const std::string &root, bool &ready) {
  // A fixture rather than a real domain: what these tests drive is the window -- input, focus,
  // presentation and shutdown -- using a text field, checkbox and radio group.
  ready = writeFile(root + "/System/Apps/Example.schema.json", R"json(
    {
      "type": "object",
      "properties": {
        "name": {"type": "string", "default": "My Desktop"},
        "enabled": {"type": "boolean", "default": true},
        "rotation": {"type": "integer", "enum": [0, 90, 180, 270], "default": 0}
      }
    }
  )json");

  // Its own bundles directory too, so the bundles the suite installs in /User/Apps stay out of it.
  settings::Registry registry(
      {root + "/System", root + "/User", root + "/Bundles", root + "/State"});
  std::vector<settings::Diagnostic> diagnostics;
  if (!registry.load(diagnostics)) {
    ready = false;
  }
  for (const auto &diagnostic : diagnostics) {
    base::logError("Window presentation: settings test tree: %s.", diagnostic.format().c_str());
    ready = false;
  }
  return registry;
}

// The form is generated from the schemas, so the control the test types into is looked up by the
// key its schema property declares rather than named here.
std::string desktopName(settings::FormWindow &application) {
  auto *field = application.form.field("apps.example.name");
  return field ? field->content.get() : std::string();
}

base::Task settingsTests(Harness &test, settings::FormWindow &application, bool cancel) {
  test.service.reconfigure(480, 660, 150);
  test.executor.spawn(application.start(std::move(test.libraryPair.second)));
  co_await test.submitted;
  test.check(co_await eventually(test, [&] { return application.host.frames() == 1; }),
             "Settings presents its initial declaration");
  auto timer = base::Timer::create();
  auto frames = application.host.frames();
  timer.setAfter(std::chrono::microseconds(100000));
  (void)co_await base::Awaitable(test.executor, timer.handle());
  test.check(frames == 1 && application.host.frames() == frames,
             "idle Settings does not submit frames");
  compositor::Event event;
  event.kind = compositor::Input::kFocused;
  test.service.post(event);
  // One Tab reaches the name field: a window over one domain has no drop-down choosing one.
  event.kind = compositor::Input::kKey;
  event.code = static_cast<uint16_t>(::Key::TAB);
  event.action = static_cast<uint8_t>(::KeyAction::PRESS);
  test.service.post(event);
  event.code = static_cast<uint16_t>(::Key::LEFT_SHIFT);
  test.service.post(event);
  // Posted straight to the window's queue, so with the text the compositor's keymap would send.
  event.code = static_cast<uint16_t>(::Key::B);
  event.text = "B";
  test.service.post(event);
  event.text.clear();
  test.check(co_await eventually(test, [&] { return desktopName(application) == "My DesktopB"; }),
             "Settings receives Tab and holds Shift before overflow");
  event.code = static_cast<uint16_t>(::Key::BACKSPACE);
  test.service.post(event);
  test.check(co_await eventually(test, [&] { return desktopName(application) == "My Desktop"; }),
             "Settings edits before overflowing input");
  // Satisfy the pending read, then overflow the backlog containing Shift's release.
  event.kind = compositor::Input::kMotion;
  test.service.post(event);
  event.kind = compositor::Input::kKey;
  event.code = static_cast<uint16_t>(::Key::LEFT_SHIFT);
  event.action = static_cast<uint8_t>(::KeyAction::RELEASE);
  test.service.post(event);
  event.kind = compositor::Input::kMotion;
  for (int i = 0; i < 300; ++i) {
    test.service.post(event);
  }
  auto field = application.host.tree().find("apps.example.name")->bounds;
  event.kind = compositor::Input::kButton;
  event.code = static_cast<uint16_t>(::Button::LEFT);
  event.action = static_cast<uint8_t>(::ButtonAction::PRESS);
  event.x = field.x + 4;
  event.y = field.y + field.height / 2;
  test.service.post(event);
  event.kind = compositor::Input::kKey;
  event.code = static_cast<uint16_t>(::Key::A);
  event.text = "a";
  test.service.post(event);
  event.text.clear();
  test.check(co_await eventually(test, [&] { return desktopName(application) != "My Desktop"; }),
             "Settings processes input following overflow");
  test.check(desktopName(application) == "aMy Desktop", "keys type the text sent with them");
  test.check(ui::names(application.host.tree().focus(), "apps.example.name"),
             "Settings binding refresh preserves focus");
  auto seed = test.raw.writeClipboardRequest();
  auto seeded = seed.initItems(1);
  seeded[0].setFormat("text/plain");
  seeded[0].setData(capnp::Data::Reader(reinterpret_cast<const capnp::byte *>("Pasted name"), 11));
  test.check((co_await seed.send()).ok(), "seed Settings clipboard input");
  event.kind = compositor::Input::kKey;
  event.action = static_cast<uint8_t>(::KeyAction::PRESS);
  event.code = static_cast<uint16_t>(::Key::LEFT_CONTROL);
  test.service.post(event);
  event.kind = compositor::Input::kSelectAll;
  test.service.post(event);
  event.kind = compositor::Input::kPaste;
  test.service.post(event);
  test.check(co_await eventually(test, [&] { return desktopName(application) == "Pasted name"; }),
             "Settings services Super paste through the combo host's parent input adapter");
  event.kind = compositor::Input::kSelectAll;
  test.service.post(event);
  event.kind = compositor::Input::kCut;
  test.service.post(event);
  test.check(co_await eventually(test, [&] { return desktopName(application).empty(); }) &&
                 test.clipboardText() == "Pasted name",
             "Settings cut copies its current selection");
  event.kind = compositor::Input::kKey;
  event.code = static_cast<uint16_t>(::Key::Z);
  event.text = "z";
  test.service.post(event);
  event.text.clear();
  test.check(co_await eventually(test, [&] { return desktopName(application) == "Pasted name"; }),
             "Settings undo restores a cut through the physical keyboard adapter");
  event.code = static_cast<uint16_t>(::Key::LEFT_CONTROL);
  event.action = static_cast<uint8_t>(::KeyAction::RELEASE);
  test.service.post(event);
  event.code = static_cast<uint16_t>(::Key::TAB);
  event.action = static_cast<uint8_t>(::KeyAction::PRESS);
  test.service.post(event);
  auto *enabled = application.form.field("apps.example.enabled");
  bool before = enabled->flag.get();
  event.code = static_cast<uint16_t>(::Key::SPACE);
  test.service.post(event);
  event.action = static_cast<uint8_t>(::KeyAction::RELEASE);
  test.service.post(event);
  test.check(co_await eventually(test, [&] { return enabled->flag.get() != before; }),
             "Settings checkbox toggles through the physical keyboard adapter");
  event.code = static_cast<uint16_t>(::Key::TAB);
  event.action = static_cast<uint8_t>(::KeyAction::PRESS);
  test.service.post(event);
  event.code = static_cast<uint16_t>(::Key::RIGHT);
  test.service.post(event);
  test.check(
      co_await eventually(
          test,
          [&] { return application.form.field("apps.example.rotation")->content.get() == "90"; }),
      "Settings radio group arrows select the next choice through physical input");
  auto nameBox = application.host.tree().find("apps.example.name")->bounds;
  event.kind = compositor::Input::kButton;
  event.code = static_cast<uint16_t>(::Button::LEFT);
  event.action = static_cast<uint8_t>(::ButtonAction::PRESS);
  event.x = nameBox.x + 4;
  event.y = nameBox.y + nameBox.height / 2;
  test.service.post(event);
  event.action = static_cast<uint8_t>(::ButtonAction::RELEASE);
  test.service.post(event);
  test.check(
      co_await eventually(
          test, [&] { return ui::names(application.host.tree().focus(), "apps.example.name"); }),
      "Settings returns focus to the field after operating choice controls");
  frames = application.host.frames();
  test.service.reconfigure(320, 420, 180);
  test.check(co_await eventually(test,
                                 [&] {
                                   // The whole width: the form keeps its own margin, so
                                   // that its status bar spans the window.
                                   return application.host.tree().root().bounds.width == 320 &&
                                          application.host.frames() > frames;
                                 }),
             "Settings presents the resized declaration");
  test.check(ui::names(application.host.tree().focus(), "apps.example.name"),
             "Settings resize preserves focus");
  // Each edit was saved as it was made: the name once Tab left it, the check box and the radio
  // group as they changed. What the form loaded back from the store says so.
  auto saved = [&](const char *key) {
    auto *field = application.form.field(key);
    return field ? field->loaded : std::string();
  };
  test.check(co_await eventually(test,
                                 [&] {
                                   return !application.saving() &&
                                          saved("apps.example.name") == "Pasted name" &&
                                          saved("apps.example.rotation") == "90";
                                 }),
             "Settings saves each edit as it is made");
  test.hold = cancel;
  test.submitted.signaled = false;
  if (cancel) {
    // A save waiting for a change to settle, and a frame waiting to be presented, at the close.
    application.form.save(settings::Form::Saving::Settled);
    application.host.invalidate();
    co_await test.submitted;
    test.check(application.saving() && !application.host.idle(),
               "Settings' window host holds its async work during held presentation");
  }
  event.kind = compositor::Input::kClose;
  test.service.post(event);
}

// Runs the Settings command on the Terminal's `keepOpen`, and whether it succeeded.
bool changeKeepOpen(std::initializer_list<const char *> change) {
  std::vector<const char *> arguments{"Settings"};
  arguments.insert(arguments.end(), change.begin(), change.end());
  base::SpawnRequest request;
  request.name = "Settings";
  request.arguments = arguments.data();
  request.argumentCount = arguments.size();
  uint64_t id = 0, ended = 0;
  int status = -1;
  return !base::spawn(request, &id) && !base::waitFor(id, true, &ended, &status) && ended == id &&
         status == 0;
}

// Launches a command-line program the way the bar does, with Loader.launch's `terminal`, and checks
// that it runs in a Terminal of its own: the process the Loader answers with is not zsh, which
// reports its own ID from inside. It stays open after zsh exits, since the bar's launches hold the
// window, unless the `keepOpen` setting is off and zsh succeeded. Returns failures.
int terminalLaunchTests() {
  constexpr const char *kReport = "/tmp/terminal-launch-test";
  auto opened = base::openService("loader");
  if (!opened.ok()) {
    base::logError("The Loader could not be reached to test a terminal launch.");
    return 1;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);

  int failures = 0;
  // Runs zsh, which exits with `status`, and checks whether its Terminal stays.
  auto launch = [&](int status, bool stays) {
    (void)::unlink(kReport);
    auto request = loader.launchRequest();
    request.setName("zsh");
    auto arguments = request.initArguments(4);
    arguments.set(0, "zsh");
    arguments.set(1, "-f");
    arguments.set(2, "-c");
    arguments.set(3, std::string("print -n $$ > ") + kReport + "; exit " + std::to_string(status));
    request.setTerminal(true);
    auto launched = request.send().wait();
    if (!launched.ok()) {
      base::logError("zsh could not be launched in a terminal (%ld).",
                     static_cast<long>(launched.status()));
      ++failures;
      return;
    }
    base::Process terminal = launched.handles.process.take();
    ObjectInfo described{};
    if (base::objectInfo(terminal.handle(), &described) != SystemCallError::kSuccess) {
      base::logError("The launched terminal could not be described.");
      terminal.terminate(1);
      ++failures;
      return;
    }

    // Polled, since nothing signals the file being written. Ten seconds is far beyond a slow TCG
    // run.
    std::string reported;
    for (int tries = 0; tries < 1000 && reported.empty(); ++tries) {
      if (int descriptor = ::open(kReport, O_RDONLY); descriptor >= 0) {
        char buffer[32] = {};
        auto count = ::read(descriptor, buffer, sizeof(buffer) - 1);
        ::close(descriptor);
        reported.assign(buffer, count > 0 ? static_cast<size_t>(count) : 0);
      }
      if (reported.empty()) {
        ::usleep(10000);
      }
    }
    (void)::unlink(kReport);

    // One that is to close is given as long, and one that is not a moment to do so wrongly.
    long code = 0;
    auto closed = terminal.tryExitCode(&code);
    for (int tries = 0; tries < (stays ? 20 : 1000) && !closed; ++tries) {
      ::usleep(10000);
      closed = terminal.tryExitCode(&code);
    }
    if (reported.empty()) {
      base::logError("zsh launched in a terminal never ran.");
      ++failures;
    } else if (reported == std::to_string(described.id)) {
      base::logError("A command-line program launched with a terminal was started by itself.");
      ++failures;
    } else if (closed == stays) {
      base::logError("The terminal a launch asked for %s when its program exited with %d.",
                     closed ? "closed" : "stayed open", status);
      ++failures;
    }

    terminal.terminate(0);
    for (int tries = 0; tries < 1000 && !terminal.tryExitCode(&code); ++tries) {
      ::usleep(10000);
    }
    if (!terminal.tryExitCode(&code)) {
      base::logError("The launched terminal did not end when terminated.");
      ++failures;
    }
  };

  // Reset first as well, for a run that ended before it could.
  (void)changeKeepOpen({"reset", "apps.terminal.keepOpen"});
  launch(0, true);
  if (changeKeepOpen({"set", "apps.terminal.keepOpen", "false"})) {
    launch(0, false);
    launch(3, true);
  } else {
    base::logError("The Terminal's keepOpen setting could not be turned off.");
    ++failures;
  }
  if (!changeKeepOpen({"reset", "apps.terminal.keepOpen"})) {
    base::logError("The Terminal's keepOpen setting could not be reset.");
    ++failures;
  }
  transport.close();
  return failures;
}
} // namespace

int testWindowPresentation() {
  int failures = 0;
  {
    Harness test;
    test.executor.spawn(titleTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(dragTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  for (bool hosted : {false, true}) {
    Harness test(hosted);
    test.executor.spawn(clipboardTests(test, hosted));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(inputTimeTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(ageTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(rawTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(timingTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(embeddedTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(attachedSampleTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(gpuBufferTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(closedCommitTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    bool watchFinished = false;
    test.executor.spawn(libraryTests(test, watchFinished));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.check(watchFinished, "shutdown drains configuration watch");
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(terminalTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(terminalScrollbackTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(terminalSelectionTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(terminalTableTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(terminalEditingTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  {
    Harness test;
    test.executor.spawn(terminalReflowTests(test));
    test.executor.run();
    test.stop();
    test.executor.drain();
    test.window.close();
    failures += test.failures;
  }
  for (bool paths : {false, true}) {
    Harness test;
    demo::Application application(test.executor, 0, paths);
    test.executor.spawn(demoTests(test, application));
    test.executor.run();
    application.stop();
    test.stop();
    test.executor.drain();
    test.check(application.result == 0, "close during presentation drains the demo cleanly");
    application.close();
    failures += test.failures;
  }
  for (bool cancel : {false, true}) {
    Harness test;
    const std::string root =
        cancel ? "/Home/Settings-window-cancel" : "/Home/Settings-window-normal";
    // A run that stopped part way leaves its tree, and the edits saved in it, on the user volume.
    removeSettingsTree(root);
    bool ready = false;
    settings::FormWindow application(test.executor, settingsRegistry(root, ready), {});
    test.check(ready, "the Settings test schema tree loads its domains");
    test.executor.spawn(settingsTests(test, application, cancel));
    test.executor.run();
    application.stop();
    test.stop();
    test.executor.drain();
    test.check(application.result == 0 && application.work == 0 && application.host.idle(),
               "Settings drains input, configuration, presentation and async work on close");
    application.close();
    removeSettingsTree(root);
    failures += test.failures;
  }
  for (const char *program :
       {"Settings", "Shell", "Files", "Editor", "Viewer", "Activity", "Setup"}) {
    const char *arguments[] = {program, "--smoke"};
    base::SpawnRequest request;
    request.name = program;
    request.arguments = arguments;
    request.argumentCount = 2;
    uint64_t id = 0, ended = 0;
    int status = -1;
    if (base::spawn(request, &id) || base::waitFor(id, true, &ended, &status) || ended != id ||
        status != 0) {
      base::logError("%s failed its smoke test.", program);
      ++failures;
    }
  }
  // The Settings window opened on one domain, as the launcher's Settings menu opens it: the
  // Display and Mouse pages, which stand in for theirs.
  for (const char *domain : {"system.display", "system.mouse"}) {
    const char *arguments[] = {"Settings", "--domain", domain, "--smoke"};
    base::SpawnRequest request;
    request.name = "Settings";
    request.arguments = arguments;
    request.argumentCount = 4;
    uint64_t id = 0, ended = 0;
    int status = -1;
    if (base::spawn(request, &id) || base::waitFor(id, true, &ended, &status) || ended != id ||
        status != 0) {
      base::logError("Settings failed its smoke test on %s.", domain);
      ++failures;
    }
  }
  // An application's settings window: the same form, over the Terminal's own domain, the
  // Editor's, the Viewer's and Activity's.
  for (const char *program : {"Editor", "Viewer", "Activity"}) {
    const char *arguments[] = {program, "--settings", "--smoke"};
    base::SpawnRequest request;
    request.name = program;
    request.arguments = arguments;
    request.argumentCount = 3;
    uint64_t id = 0, ended = 0;
    int status = -1;
    if (base::spawn(request, &id) || base::waitFor(id, true, &ended, &status) || ended != id ||
        status != 0) {
      base::logError("%s's settings window failed its smoke test.", program);
      ++failures;
    }
  }
  {
    const char *arguments[] = {"Terminal", "--settings", "--smoke"};
    base::SpawnRequest request;
    request.name = "Terminal";
    request.arguments = arguments;
    request.argumentCount = 3;
    uint64_t id = 0, ended = 0;
    int status = -1;
    if (base::spawn(request, &id) || base::waitFor(id, true, &ended, &status) || ended != id ||
        status != 0) {
      base::logError("Terminal's settings window failed its smoke test.");
      ++failures;
    }
  }
  {
    const char *arguments[] = {
        "Terminal", "/Desktop/Tools/zsh", "-f", "-c",
        "[[ $HOME == /Home && $PWD == /Home && $PATH == /Desktop/Tools:/Desktop/Apps && "
        "$TERM == xterm-256color && $COLORTERM == truecolor && $DESKTOP_LAUNCH_TEST == inherited "
        "&& -t 0 && -t 1 && -t 2 ]] || exit 17"};
    const char *environment[] = {"HOME=/Home", "PATH=/Desktop/Tools:/Desktop/Apps",
                                 "TERM=xterm-256color", "COLORTERM=truecolor",
                                 "DESKTOP_LAUNCH_TEST=inherited"};
    base::SpawnRequest request;
    request.name = "Terminal";
    request.arguments = arguments;
    request.argumentCount = 5;
    request.environment = environment;
    request.environmentCount = 5;
    request.directory = "/Home";
    uint64_t id = 0, ended = 0;
    int status = -1;
    if (base::spawn(request, &id) || base::waitFor(id, true, &ended, &status) || ended != id ||
        status) {
      base::logError("Terminal did not preserve the child environment and terminal streams.");
      ++failures;
    }
  }
  {
    const char *arguments[] = {"Terminal", "TestSuite", "--terminal"};
    base::SpawnRequest request;
    request.name = "Terminal";
    request.arguments = arguments;
    request.argumentCount = 3;
    uint64_t id = 0, ended = 0;
    int status = -1;
    if (base::spawn(request, &id) || base::waitFor(id, true, &ended, &status) || ended != id ||
        status) {
      base::logError("The C library's view of a Terminal was wrong (%d).", status);
      ++failures;
    }
  }
  failures += terminalLaunchTests();
  const char *modes[] = {nullptr, "--scene=paths"};
  for (auto mode : modes) {
    const char *arguments[] = {
        "ui-demo", mode && std::strcmp(mode, "--scene=paths") == 0 ? "--frames=3" : "--frames=120",
        mode};
    base::SpawnRequest request;
    request.name = "ui-demo";
    request.arguments = arguments;
    request.argumentCount = mode ? 3 : 2;
    uint64_t id = 0, ended = 0;
    int status = -1;
    if (base::spawn(request, &id) || base::waitFor(id, true, &ended, &status) || ended != id ||
        status != 0) {
      base::logError("Skia drawing demo failed its smoke test.");
      ++failures;
    }
  }
  base::logInfo("Window presentation tests: %d failures.", failures);
  return failures;
}
} // namespace desktop
