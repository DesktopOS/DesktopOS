#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <cstdlib>
#include <cstring>
#include <string>
#include <ui/appearance.h>
#include <ui/files/browser.h>
#include <ui/files/listing.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <unistd.h>

// The Files application: a window browsing folders. See apps/files/README.md.
namespace desktop {
namespace {
class Files {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Files &owner;
    explicit Work(Files &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

public:
  Files(base::Executor &executor, std::string start, bool smoke)
      : executor_(executor), start_(std::move(start)), smoke_(smoke),
        browser_(
            {.load =
                 [this](std::string path, uint64_t request) {
                   ui::files::load(executor_, host, browser_, lifetime_, std::move(path), request);
                 },
             .opened =
                 [this](const ui::files::Entry &entry) {
                   browser_.report("No application opens " + entry.name + " yet.");
                 },
             .selected = [this] { titled(); },
             .shown = [this](const std::string &folder) { folders_.follow(browser_, folder); }}),
        host(
            executor, [this] { return browser_.view("browser", lifetime_); }, fonts_, pictures_,
            appearance_.current().colors, hostOptions()),
        menu_(executor, host.window(), appearance_.current(),
              {.program = "Files", .idle = [this] { stopIfIdle(); }}) {}

  int result = 0;

  base::Task start() {
    Work held(*this);
    auto opened = co_await host.window().open("Files");
    if (!running_) {
      co_return;
    }
    if (!opened) {
      fail("Could not open a window.");
      co_return;
    }
    if (!fonts_.open(appearance_.current())) {
      fail("Could not load the window's font.");
      co_return;
    }
    appearance_.follow(executor_, [this] {
      if (running_) {
        fonts_.restyle(appearance_.current());
        menu_.restyle();
        host.invalidate();
      }
    });
    browser_.showHidden(settings_.showHidden());
    settings_.follow(executor_, [this] {
      if (running_) {
        browser_.showHidden(settings_.showHidden());
        menu_.setRoot(menu());
        host.invalidate();
      }
    });
    menu_.setRoot(menu());
    if (!host.start()) {
      co_return;
    }
    if (const auto *table = host.tree().find("files")) {
      host.tree().focusOn(table->id);
    }
    browser_.go(start_);
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    folders_.stop();
    menu_.stop();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return work_ == 0 && host.idle() && menu_.idle(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Files";
    options.padding = 4;
    options.tooltips = true;
    // The window's menu, and the keys the browser answers that its controls do not.
    options.intercept = [this](const window::Event &event) {
      if (menu_.accept(event)) {
        return true;
      }
      if (shortcuts_.accept(browser_, host.tree(), event)) {
        host.invalidate();
        return true;
      }
      return false;
    };
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    // A smoke test ends once the first folder has been listed and drawn, failing if it could not
    // be.
    options.presented = [this] {
      if (smoke_ && !browser_.loading()) {
        result = browser_.folder().empty() ? 1 : 0;
        stop();
      }
    };
    return options;
  }

  // The window's menu: going back, forward and up, listing again, and whether hidden files show.
  ui::launcher::Item menu() {
    ui::launcher::Item root;
    root.kind = ui::launcher::Item::Kind::kMenu;
    auto action = [&](std::string name, std::string identity, std::string shortcut,
                      std::function<void()> run) {
      ui::launcher::Item item;
      item.name = std::move(name);
      item.identity = std::move(identity);
      item.shortcut = std::move(shortcut);
      item.run = [this, run = std::move(run)] {
        run();
        host.invalidate();
      };
      root.children.push_back(std::move(item));
    };
    action("Back", "back", "Alt+Left", [this] { browser_.back(); });
    action("Forward", "forward", "Alt+Right", [this] { browser_.forward(); });
    action("Up", "up", "Alt+Up", [this] { browser_.up(); });
    action("Refresh", "refresh", "F5", [this] { browser_.refresh(); });
    bool shown = settings_.showHidden();
    action(shown ? "Hide Hidden Files" : "Show Hidden Files", "hidden", "",
           [this, shown] { settings_.setShowHidden(!shown); });
    root.children.back().keywords = {"dot", "hidden", "show", "hide"};
    return root;
  }

  // The window is titled with the folder it shows.
  void titled() {
    const auto &folder = browser_.folder();
    if (folder.empty() || folder == title_) {
      return;
    }
    title_ = folder;
    auto name = folder == "/" ? std::string("/") : ui::files::leaf(folder);
    host.perform([this, name = std::move(name)] { return host.window().setTitle(name); });
  }

  void stopIfIdle() {
    if (!running_ && drained()) {
      executor_.stop();
    }
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }

  base::Executor &executor_;
  std::string start_;
  bool smoke_ = false;
  bool running_ = true;
  unsigned work_ = 0;
  std::string title_;
  ui::Lifetime lifetime_;
  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  ui::files::FileSettings settings_;
  ui::files::Shortcuts shortcuts_;
  ui::files::FolderWatch folders_{executor_};
  ui::files::Browser browser_;

public:
  ui::WindowHost host;

private:
  ui::launcher::ApplicationMenu menu_;
};

// Where the window starts: the folder named on the command line, relative to the working
// directory, or the home folder.
std::string startingFolder(const char *named) {
  std::string base = "/";
  if (char cwd[1024]; getcwd(cwd, sizeof(cwd))) {
    base = cwd;
  }
  if (named) {
    return ui::files::normalize(named, base);
  }
  const char *home = std::getenv("HOME");
  return home && *home ? ui::files::normalize(home, base) : "/Home";
}
} // namespace

int run(int argc, char **argv) {
  bool smoke = false;
  const char *named = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (!named && argv[i][0] != '-') {
      named = argv[i];
    } else {
      std::fprintf(stderr, "Usage: Files [--smoke] [folder]\n");
      return 1;
    }
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Files application(executor, startingFolder(named), smoke);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Files did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop

int main(int argc, char **argv, char **) { return desktop::run(argc, argv); }
