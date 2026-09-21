#include "model.h"
#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cstdio>
#include <ctime>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <keyboard.capnp.h>
#include <loader.rpc.h>
#include <service_registry.rpc.h>
#include <string>
#include <ui/input.h>
#include <ui/paint.h>
#include <utility>
#include <window/window.h>

namespace desktop::shell {
class Application {
  struct Work {
    Application &app;
    Work(Application &app) : app(app) { ++app.work_; }
    ~Work() {
      if (--app.work_ == 0 && !app.running_) {
        app.executor_.stop();
      }
    }
  };

public:
  Application(base::Executor &executor, char **environment, bool smoke)
      : executor_(executor), window_(executor), environment_(environment), smoke_(smoke) {
    model_.launch = [this](std::string name) {
      status_.clear();
      invalidate();
      executor_.spawn(launch(std::move(name)));
    };
  }
  void stop() {
    running_ = false;
    model_.lifetime.cancel();
    window_.stop();
    timer_.close();
    if (waiter_) {
      executor_.ready(std::exchange(waiter_, {}));
    }
    if (!work_) {
      executor_.stop();
    }
  }
  void close() { window_.close(); }
  int result = 0;
  base::Task start() {
    Work held(*this);
    if (!co_await window_.open("Desktop", window::Role::kPanel)) {
      fail("Could not open desktop panel");
      co_return;
    }
    font_ = font::Font::open("NotoSans-Regular");
    if (!font_) {
      fail("Could not open desktop font");
      co_return;
    }
    tree_.update(model_.view());
    tree_.layout(400, 36, 4);
    tree_.key(ui::Key::Tab);
    executor_.spawn(render());
    executor_.spawn(input());
    executor_.spawn(configure());
    executor_.spawn(clock());
  }

private:
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }
  void invalidate() {
    tree_.update(model_.view());
    dirty_ = true;
    if (waiter_) {
      executor_.ready(std::exchange(waiter_, {}));
    }
  }
  struct Changed {
    Application &app;
    bool await_ready() const { return app.dirty_ || !app.running_; }
    void await_suspend(std::coroutine_handle<> handle) { app.waiter_ = handle; }
    void await_resume() const {}
  };
  base::Task launch(std::string name) {
    Work held(*this);
    base::rpc::Client registryTransport(executor_, base::bootstrapChannel(),
                                        rpc::ServiceRegistry::kInterfaceId);
    rpc::ServiceRegistry::Client registry(registryTransport);
    registryTransport.start();
    auto open = registry.openRequest();
    open.setName("loader");
    auto opened = co_await open.send();
    registryTransport.stop();
    if (!opened.ok()) {
      status_ = "Loader unavailable";
      invalidate();
      co_return;
    }
    base::Channel channel{base::ChannelRef(opened.handles.service)};
    base::rpc::Client transport(executor_, channel.handle(), rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.launchRequest();
    request.setName(name.c_str());
    auto arguments = request.initArguments(1);
    arguments.set(0, name.c_str());
    unsigned count = 0;
    while (environment_ && environment_[count]) {
      ++count;
    }
    auto environment = request.initEnvironment(count);
    for (unsigned i = 0; i < count; ++i) {
      environment.set(i, environment_[i]);
    }
    auto launched = co_await request.send();
    transport.stop();
    if (launched.ok()) {
      base::Process child{base::ProcessRef(launched.handles.process)};
      status_.clear();
    } else {
      status_ = "Could not launch " + name;
      base::logError("%s (%ld)", status_.c_str(), static_cast<long>(launched.status()));
    }
    invalidate();
  }
  base::Task input() {
    Work held(*this);
    std::vector<window::Event> events;
    while (running_) {
      if (!co_await window_.input(events)) {
        stop();
        co_return;
      }
      for (const auto &event : events) {
        if (!running_) {
          co_return;
        }
        if (event.kind == window::Input::kKey && event.keyAction == 1 &&
            event.key == static_cast<uint16_t>(::Key::ENTER) && tree_.active() &&
            tree_.focus() == "app" && !model_.name.get().empty()) {
          model_.submit();
        } else if (input_.accept(tree_, event)) {
          status_.clear();
          invalidate();
        }
      }
    }
  }
  base::Task configure() {
    Work held(*this);
    while (running_) {
      if (!co_await window_.reconfigured()) {
        stop();
        co_return;
      }
      invalidate();
    }
  }
  base::Task clock() {
    Work held(*this);
    timer_ = base::Timer::create();
    while (running_) {
      timer_.set(kSystemCallTimerRelative, (60 - std::time(nullptr) % 60) * 1000000);
      auto outcome = co_await base::Awaitable(executor_, timer_.handle());
      if (!running_ || outcome != SystemCallError::kSuccess) {
        co_return;
      }
      invalidate();
    }
  }
  base::Task render() {
    Work held(*this);
    while (running_) {
      co_await Changed{*this};
      if (!running_) {
        break;
      }
      auto frame = co_await window_.acquire();
      if (!running_) {
        break;
      }
      if (!frame.valid()) {
        fail("Could not acquire desktop frame");
        break;
      }
      auto configuration = frame.configuration();
      if (scale_ != configuration.scale) {
        text_.reset();
        face_ = font_->at(window::pixelsFor(14, configuration.scale));
        if (!face_) {
          fail("Could not size desktop font");
          break;
        }
        text_ = std::make_unique<drawing::Text>(*face_);
        scale_ = configuration.scale;
      }
      dirty_ = false;
      auto surface = frame.surface();
      {
        auto raster =
            drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
        if (!raster) {
          fail("Could not paint desktop");
          break;
        }
        auto &canvas = *raster->getCanvas();
        float scale = scale_ / 120.0f;
        auto label = [&](std::string_view value, int x, int y) {
          text_->draw(canvas, value, x * scale, y * scale, drawing::opaque(0x182535));
        };
        tree_.layout(std::min(400u, configuration.width > 100 ? configuration.width - 100 : 0u),
                     configuration.height, 4);
        if (!ui::paint(canvas, tree_, *text_, scale)) {
          fail("Could not paint launch field");
          break;
        }
        auto now = std::time(nullptr);
        char clock[32] = "--:--";
        if (auto *local = std::localtime(&now)) {
          std::strftime(clock, sizeof(clock), "%H:%M", local);
        }
        text_->draw(canvas, clock,
                    std::max(0, static_cast<int>(surface.width) - text_->measure(clock) -
                                    static_cast<int>(12 * scale)),
                    24 * scale, drawing::opaque(0x182535));
        if (!status_.empty() && configuration.width > 500) {
          label(status_, 410, 24);
        }
      }
      window::Rectangle damage{0, 0, surface.width, surface.height};
      auto outcome = co_await window_.commit(std::move(frame), &damage, 1);
      if (!running_) {
        break;
      }
      if (outcome == window::CommitResult::kReconfigured) {
        invalidate();
        continue;
      }
      if (outcome != window::CommitResult::kPresented) {
        fail("Could not present desktop");
        break;
      }
      if (!presented_) {
        presented_ = true;
        base::logInfo("Desktop shell is ready.");
      }
      if (smoke_) {
        stop();
      }
    }
  }
  base::Executor &executor_;
  window::Window window_;
  char **environment_;
  bool smoke_, running_ = true, dirty_ = true, presented_ = false;
  unsigned work_ = 0;
  std::coroutine_handle<> waiter_;
  base::Timer timer_;
  std::unique_ptr<font::Font> font_;
  std::unique_ptr<font::Face> face_;
  std::unique_ptr<drawing::Text> text_;
  uint32_t scale_ = 0;
  Model model_;
  ui::Tree tree_;
  ui::Input input_;
  std::string status_;
};
} // namespace desktop::shell
int main(int argc, char **argv, char **envp) {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::shell::Application app(executor, envp,
                                  argc == 2 && std::string_view(argv[1]) == "--smoke");
  executor.spawn(app.start());
  executor.run();
  app.close();
  return app.result;
}
