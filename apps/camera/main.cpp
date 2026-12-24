/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Camera
 *   Desktop Camera Application
 **********************************************************/
#include "picture.h"
#include "stream.h"

#include "include/core/SkBitmap.h"
#include "include/core/SkImage.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/worker.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <open.capnp.h>
#include <open.rpc.h>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/commands.h>
#include <ui/host.h>
#include <ui/image.h>
#include <unistd.h>
#include <vector>
#include <window/window.h>

// Camera: what a camera sees, as a mirror shows it, and photos of it saved in Pictures. The
// pictures go to a surface embedded in the window, so showing one redraws nothing of the window.
// See drivers/camera.md#the-camera-application.
namespace desktop::camera {
namespace {
constexpr const char *kFolder = "/Home/Pictures";
constexpr int kAttempts = 100;

std::string textOf(Size size) {
  return std::to_string(size.width) + " × " + std::to_string(size.height);
}

struct Saved {
  std::string path;
  int error = 0;
};

// Writes a photo under a name of its own, the time it was taken.
Saved save(const std::vector<uint8_t> &file) {
  std::error_code error;
  std::filesystem::create_directories(kFolder, error);
  if (error) {
    return {{}, error.value()};
  }
  auto now = std::time(nullptr);
  std::tm when{};
  localtime_r(&now, &when);
  char name[64];
  std::strftime(name, sizeof(name), "Photo %Y-%m-%d %H.%M.%S", &when);
  for (int attempt = 1; attempt <= kAttempts; ++attempt) {
    auto path = std::string(kFolder) + "/" + name +
                (attempt > 1 ? " " + std::to_string(attempt) : std::string()) + ".jpg";
    auto descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (descriptor < 0) {
      if (errno == EEXIST) {
        continue;
      }
      return {{}, errno};
    }
    int failed = 0;
    for (size_t written = 0; !failed && written < file.size();) {
      auto count = ::write(descriptor, file.data() + written, file.size() - written);
      if (count > 0) {
        written += static_cast<size_t>(count);
      } else {
        failed = errno ? errno : EIO;
      }
    }
    if (::close(descriptor) != 0 && !failed) {
      failed = errno;
    }
    if (failed) {
      ::unlink(path.c_str());
      return {{}, failed};
    }
    return {path, 0};
  }
  return {{}, EEXIST};
}

class Application {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Application &owner;
    explicit Work(Application &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

public:
  explicit Application(base::Executor &executor)
      : executor_(executor), worker_(executor, "pictures"), commands_([this] { return declare(); }),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.current().colors,
            hostOptions()) {
    embedded_->offer = [this](base::Channel channel) {
      if (running_ && channel.valid()) {
        executor_.spawn(attach(std::move(channel)));
      }
    };
  }

  int result = 0;

  base::Task start() {
    Work held(*this);
    auto opened = co_await host.window().open("Camera");
    if (!running_) {
      co_return;
    }
    if (!opened || !fonts_.open(appearance_.current())) {
      base::logError("Could not open a window.");
      result = 1;
      stop();
      co_return;
    }
    (void)co_await host.window().setSize(720, 460);
    if (!running_) {
      co_return;
    }
    appearance_.follow(executor_, [this] {
      if (running_) {
        fonts_.restyle(appearance_.current());
        host.invalidate();
      }
    });
    if (host.start()) {
      executor_.spawn(follow());
    }
  }

  void stop() {
    running_ = false;
    ++runs_;
    lifetime_.cancel();
    for (auto *stream : streams_) {
      stream->close();
    }
    if (surface_) {
      surface_->stop();
    }
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return work_ == 0 && host.idle(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Camera";
    options.padding = 0;
    options.commands = &commands_;
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    return options;
  }

  std::vector<ui::Command> declare() {
    std::vector<ui::Command> commands;
    commands.push_back({.id = "take-photo",
                        .title = "Take Photo",
                        .chord = ui::Chord::parse("Space").value_or(ui::Chord()),
                        .enabled = seen_,
                        .run = [this] { wanted_ = true; }});
    return commands;
  }

  // Keeps the list of cameras, moving to another when the one shown goes, or to the first there is.
  base::Task follow() {
    Work held(*this);
    Stream cameras(executor_);
    streams_.push_back(&cameras);
    auto status = co_await cameras.open();
    uint32_t generation = 0;
    while (running_ && status == SystemCallError::kSuccess) {
      std::vector<Camera> listed;
      status = co_await cameras.list(generation, listed);
      if (!running_ || status != SystemCallError::kSuccess) {
        break;
      }

      // An infrared sensor sees for recognizing faces, so it comes last.
      std::ranges::stable_partition(listed, [](const Camera &camera) { return !camera.infrared; });
      cameras_ = std::move(listed);
      if (!current()) {
        chosen_.set(cameras_.empty() ? "" : cameras_.front().name);
        size_.set("");
        restart();
      }
      host.invalidate();
    }
    std::erase(streams_, &cameras);
    if (running_) {
      cameras_.clear();
      say("Could not reach the cameras: " + why(status) + ".");
      restart();
    }
  }

  const Camera *current() const {
    auto found = std::ranges::find(cameras_, chosen_.get(), &Camera::name);
    return found == cameras_.end() ? nullptr : &*found;
  }

  // Shows the camera and size now chosen in place of the ones shown.
  void restart() {
    ++runs_;
    for (auto *stream : streams_) {
      if (stream == showing_) {
        stream->close();
      }
    }
    seen_ = false;
    wanted_ = false;
    embedded_->showing = false;
    const auto *camera = current();
    if (!camera) {
      size_.set("");
      placeholder_.reset();
      host.invalidate();
      return;
    }

    // The size chosen, if this camera has it.
    auto sizes = sizesOf(camera->formats);
    auto size = std::ranges::find(sizes, size_.get(), textOf);
    auto format = (size == sizes.end()) ? choose(camera->formats)
                                        : choose(camera->formats, size->width, size->height);
    if (!format) {
      return;
    }
    size_.set(textOf({camera->formats[*format].width, camera->formats[*format].height}));
    photo_.clear();
    say("");
    executor_.spawn(show(*camera, *format, runs_));
  }

  // Shows a camera until another is chosen, it ends or the application does.
  base::Task show(Camera camera, size_t format, uint64_t run) {
    Work held(*this);
    Stream stream(executor_);
    streams_.push_back(&stream);
    showing_ = &stream;
    auto status = co_await stream.open();
    if (status == SystemCallError::kSuccess && run == runs_) {
      status = co_await stream.start(camera, format);
    }
    if (status == SystemCallError::kSuccess && run == runs_) {
      const auto &shown = stream.format();
      size_.set(textOf({shown.width, shown.height}));
      placeholder_ = blank(shown);
      host.invalidate();
      status = co_await present(stream, run);
    }
    std::erase(streams_, &stream);
    if (showing_ == &stream) {
      showing_ = nullptr;
    }
    if (run == runs_) {
      seen_ = false;
      embedded_->showing = false;
      say(camera.name + " cannot be shown: " + why(status) + ".");
    }
  }

  base::Async<SystemCallError> present(Stream &stream, uint64_t run) {
    auto format = stream.format();
    window::Samples samples{format.bt709 ? window::Samples::Matrix::kBt709
                                         : window::Samples::Matrix::kBt601,
                            format.fullRange, false};
    window::Rectangle all{0, 0, format.width, format.height};
    while (run == runs_) {
      Picture picture;
      auto status = co_await stream.next(picture);
      if (status != SystemCallError::kSuccess || run != runs_) {
        co_return status;
      }
      if (std::exchange(wanted_, false)) {
        executor_.spawn(
            keep(format, std::vector<uint8_t>(picture.bytes.begin(), picture.bytes.end())));
      }

      auto surface = surface_;
      if (!surface) {
        continue;
      }
      auto frame = co_await surface->acquire(format.width, format.height, samples);
      if (run != runs_) {
        break;
      }
      if (!frame.valid()) {
        // The window has another surface for it, or is closing.
        if (surface_ == surface) {
          surface_.reset();
        }
        continue;
      }
      auto into = frame.planes();
      Planes planes{into.luma, into.lumaStride, into.chroma, into.chromaStride};
      auto drawn = co_await worker_.run(
          [format, bytes = picture.bytes, planes] { return draw(format, bytes, planes, true); });
      if (!drawn || run != runs_) {
        continue;
      }
      (void)co_await surface->commit(std::move(frame), &all, 1);
      if (run == runs_ && !std::exchange(seen_, true)) {
        embedded_->showing = true;
        host.invalidate();
      }
    }
    co_return SystemCallError::kSuccess;
  }

  // Draws on the surface the window embedded for the pictures.
  base::Task attach(base::Channel channel) {
    Work held(*this);
    auto surface = std::make_shared<window::Window>(executor_);
    if (co_await surface->attach(std::move(channel)) && running_) {
      if (surface_) {
        surface_->stop();
      }
      surface_ = surface;
      seen_ = false;
    }
  }

  // Saves a picture in Pictures.
  base::Task keep(Format format, std::vector<uint8_t> bytes) {
    Work held(*this);
    auto saved = co_await worker_.run([format, bytes = std::move(bytes)] {
      auto file = encode(format, bytes);
      return file.empty() ? Saved{{}, EIO} : save(file);
    });
    if (!running_) {
      co_return;
    }
    if (saved.error) {
      photo_.clear();
      say(std::string("Could not save the photo: ") + std::strerror(saved.error) + ".");
    } else {
      photo_ = saved.path;
      say("Saved " + saved.path.substr(saved.path.rfind('/') + 1) + ".");
    }
  }

  base::Async<bool> openPhoto(std::string path) {
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.filesRequest();
    auto files = request.initFiles(1);
    files[0].setPath(path.c_str());
    files[0].setWrite(true);
    auto answer = co_await request.send();
    transport.stop();
    if (running_ && !answer.ok() && answer.status() != SystemCallError::kCanceled) {
      say("Could not open the photo.");
    }
    co_return answer.ok();
  }

  // A black picture of the camera's proportions, to give its pictures their place in the window.
  static sk_sp<SkImage> blank(const Format &format) {
    SkBitmap bitmap;
    bitmap.allocN32Pixels(static_cast<int>(std::max(1u, format.width / 8)),
                          static_cast<int>(std::max(1u, format.height / 8)), true);
    bitmap.eraseColor(SK_ColorBLACK);
    bitmap.setImmutable();
    return bitmap.asImage();
  }

  ui::Element view() {
    auto token = lifetime_.token();
    std::vector<ui::Element> showing;
    if (placeholder_) {
      auto picture =
          ui::image("picture", placeholder_, chosen_.get(), ui::ImageSize::Fit, embedded_);
      picture.width = ui::fill();
      picture.height = ui::fill();
      showing.push_back(std::move(picture));
    }
    auto stage = ui::layers("stage", std::move(showing), {.backdrop = 0xff000000});
    stage.width = ui::fill();
    stage.height = ui::fill();

    std::vector<ui::Element> controls;
    std::vector<std::string> names;
    for (const auto &camera : cameras_) {
      names.push_back(camera.name);
    }
    if (names.size() > 1) {
      auto box = ui::comboBox("camera", std::move(names), chosen_.bind(), {token, [this] {
                                                                             size_.set("");
                                                                             restart();
                                                                           }});
      box.width = ui::fixed(200);
      controls.push_back(std::move(box));
    }
    if (const auto *camera = current()) {
      std::vector<std::string> sizes;
      for (auto size : sizesOf(camera->formats)) {
        sizes.push_back(textOf(size));
      }
      auto box =
          ui::comboBox("size", std::move(sizes), size_.bind(), {token, [this] { restart(); }});
      box.width = ui::fixed(110);
      controls.push_back(std::move(box));
    }
    controls.push_back(ui::spacer("space"));
    controls.push_back(
        ui::defaultButton("take", "Take Photo", {token, [this] { wanted_ = true; }}, seen_));

    auto message = message_;
    if (message.empty() && cameras_.empty()) {
      message = "No camera.";
    }
    std::vector<ui::Element> status{ui::label("message", message)};
    if (!photo_.empty()) {
      status.push_back(ui::button(
          "open", "Open",
          {token, [this] { host.perform([this, path = photo_] { return openPhoto(path); }); }}));
    }

    auto root =
        ui::column("window",
                   {std::move(stage),
                    ui::column("bar", {ui::row("controls", std::move(controls))}, {.inset = 8}),
                    ui::statusBar("status", std::move(status))},
                   {.gap = 0});
    root.width = ui::fill();
    root.height = ui::fill();
    return root;
  }

  void say(std::string message) {
    message_ = std::move(message);
    host.invalidate();
  }

  void stopIfIdle() {
    if (!running_ && drained()) {
      executor_.stop();
    }
  }

  base::Executor &executor_;
  base::Worker worker_;
  bool running_ = true;
  unsigned work_ = 0;
  ui::Lifetime lifetime_;
  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();

  std::vector<Camera> cameras_;
  ui::State<std::string> chosen_{""};
  ui::State<std::string> size_{""};

  // The connections to the service, for stop to end, and the one whose pictures are shown. `runs_`
  // counts what has been shown, so what is left of an earlier one sees it is over.
  std::vector<Stream *> streams_;
  Stream *showing_ = nullptr;
  uint64_t runs_ = 0;

  // Where the pictures go, and whether one has been shown there.
  std::shared_ptr<ui::Embedded> embedded_ = std::make_shared<ui::Embedded>();
  std::shared_ptr<window::Window> surface_;
  sk_sp<SkImage> placeholder_;
  bool seen_ = false;

  // Whether the next picture is to be kept, and the last one that was.
  bool wanted_ = false;
  std::string photo_;
  std::string message_;

  // After what its declaration reads.
  ui::Commands commands_;

public:
  ui::WindowHost host;
};
} // namespace

int run() {
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Application application(executor);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Camera did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop::camera

int main(int, char **, char **) { return desktop::camera::run(); }
