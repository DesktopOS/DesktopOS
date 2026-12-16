#include <algorithm>
#include <base/log.h>
#include <cmath>
#include <settings/state.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <utility>

namespace desktop::ui::launcher {
namespace {

// The space around the field and rows, as the Shell's launcher has.
constexpr float kPadding = 8;

uint32_t units(float length) { return static_cast<uint32_t>(std::ceil(length)); }

} // namespace

// One showing of the menu: its window's host, and the height its window was last given, which the
// panel's rows change as they are typed into.
struct ApplicationMenu::Session {
  std::unique_ptr<WindowHost> host;
  float height = 0;
  float wanted = 0;
  bool opening = true, closing = false, resizing = false;
  std::coroutine_handle<> resized;
};

// Counts toward idle for as long as a task it was reserved for runs. Reserved where the task is
// spawned, so work that has not started yet still counts.
struct ApplicationMenu::Release {
  ApplicationMenu &menu;
  ~Release() {
    --menu.work_;
    menu.checkIdle();
  }
};

ApplicationMenu::ApplicationMenu(base::Executor &executor, window::Window &owner,
                                 Commands &commands, const Appearance &appearance, Options options)
    : executor_(executor), owner_(owner), commands_(commands), appearance_(appearance),
      options_(std::move(options)),
      panel_({.width = options_.width,
              .padding = kPadding,
              .history = options_.program.empty()
                             ? std::string()
                             : settings::state::file(options_.program, "Menu.json")},
             {.invalidate =
                  [this] {
                    if (auto *shown = host()) {
                      shown->invalidate();
                    }
                  },
              .close = [this] { close(); }}) {
  rebuild();
  commands_.watch(lifetime_.token(), [this](Commands::Heard heard) {
    if (heard == Commands::Heard::kChanged) {
      rebuild();
    }
  });
}

ApplicationMenu::~ApplicationMenu() = default;

// A row for each command, in its submenu, with the keys that run it now and its state, which
// choosing runs by its id, so the command is the one the window has when it is chosen.
void ApplicationMenu::rebuild() {
  Item root;
  root.kind = Item::Kind::kMenu;
  for (const auto &command : commands_.all()) {
    Item item;
    item.name = command.title;
    item.identity = command.id;
    item.keywords = command.keywords;
    item.shortcut = commands_.chord(command).text();
    item.destructive = command.destructive;
    item.enabled = command.enabled;
    item.checked = command.checked;
    item.radio = command.radio;
    item.run = [this, id = command.id] { commands_.run(id); };
    place(root, std::move(item), command.menu, command.separated);
  }
  panel_.model().setRoot(std::move(root));
  if (auto *shown = host()) {
    shown->invalidate();
  }
}

bool ApplicationMenu::accept(const window::Event &event) {
  if (event.kind != window::Input::kMenu) {
    return false;
  }
  // A press on the icon that closed the menu asks for it again; it stays closed.
  if (session_) {
    close();
  } else if (!event.dismissedPopup) {
    open();
  }
  return true;
}

void ApplicationMenu::open() {
  if (stopped_ || session_) {
    return;
  }
  const char *name = options_.program.empty() ? "application" : options_.program.c_str();
  if (!fontsOpen_) {
    if (!fonts_.open(appearance_)) {
      base::logWarning("The %s menu's font could not be opened.", name);
      return;
    }
    fontsOpen_ = true;
  }
  if (!pictures_) {
    pictures_.emplace(Pictures::installed());
  }
  colors_ = hudColors(appearance_.colors, HudSurface::Popup);
  panel_.reset();

  session_ = std::make_unique<Session>();
  auto &session = *session_;
  WindowHost::Options options;
  options.name = std::string(name) + " menu";
  options.padding = kPadding;
  // Losing focus closes it, as a press elsewhere does through the focus it moves, and so does the
  // compositor withdrawing it.
  options.intercept = [this, &session](const window::Event &event) {
    if (event.kind == window::Input::kUnfocused || event.kind == window::Input::kClose) {
      if (session_.get() == &session) {
        close();
      }
      return true;
    }
    return panel_.accept(event);
  };
  options.ended = [this, &session](WindowHost::End) {
    if (session_.get() == &session) {
      close();
    }
  };
  session.host = std::make_unique<WindowHost>(
      executor_,
      [this, &session] {
        // The compositor gives the menu less than it asks for where the room below or above its
        // icon is shorter, and the panel scrolls.
        panel_.textGrowth(fonts_.growth());
        auto content =
            panel_.content(session.opening ? 0 : session.host->window().configuration().height);
        sized(session);
        return content;
      },
      fonts_, *pictures_, colors_, std::move(options));
  panel_.textGrowth(fonts_.growth());
  (void)panel_.content();
  session.height = session.wanted = panel_.height();
  ++work_;
  executor_.spawn(opening(session));
}

base::Task ApplicationMenu::opening(Session &session) {
  Release held{*this};
  auto opened = co_await owner_.openMenu(session.host->window(), units(panel_.width()),
                                         units(session.height));
  session.opening = false;
  if (!opened || session.closing) {
    if (!opened && !session.closing) {
      base::logWarning("The %s menu could not be opened.",
                       options_.program.empty() ? "application" : options_.program.c_str());
    }
    session.host->stop();
    session.host->close();
    forget(session);
    co_return;
  }
  // The search field has the keyboard from the start, so typing finds at once.
  if (session.host->start()) {
    session.host->tree().key(ui::Key::Tab);
  }
  sized(session);
}

// Gives the window the height the rows now need. The compositor places it again below the icon, and
// it draws nothing until it has the new size.
void ApplicationMenu::sized(Session &session) {
  session.wanted = panel_.height();
  if (session.opening || session.closing || session.wanted == session.height) {
    return;
  }
  session.host->hold();
  if (session.resizing) {
    return;
  }
  session.resizing = true;
  ++work_;
  executor_.spawn(resizing(session));
}

base::Task ApplicationMenu::resizing(Session &session) {
  Release held{*this};
  do {
    while (!session.closing && session.wanted != session.height) {
      session.height = session.wanted;
      if (!co_await session.host->window().setSize(units(panel_.width()), units(session.height))) {
        break;
      }
    }
    // Rebuilds the rows for the height given, which may want another.
    (void)co_await session.host->release();
  } while (!session.closing && session.wanted != session.height);
  session.resizing = false;
  if (session.resized) {
    executor_.ready(std::exchange(session.resized, {}));
  }
}

void ApplicationMenu::close() {
  if (!session_) {
    return;
  }
  auto &session = *session_;
  session.closing = true;
  session.host->stop();
  retiring_.push_back(std::move(session_));
  // One still opening is released by its open.
  if (!session.opening) {
    ++work_;
    executor_.spawn(releasing(session));
  }
}

base::Task ApplicationMenu::releasing(Session &session) {
  Release held{*this};
  co_await session.host->drain();
  struct Resized {
    Session &session;
    bool await_ready() const { return !session.resizing; }
    void await_suspend(std::coroutine_handle<> next) { session.resized = next; }
    void await_resume() const {}
  };
  co_await Resized{session};
  session.host->close();
  forget(session);
}

void ApplicationMenu::forget(Session &session) {
  if (session_.get() == &session) {
    session_.reset();
  }
  std::erase_if(retiring_, [&](const auto &held) { return held.get() == &session; });
}

void ApplicationMenu::restyle() {
  if (fontsOpen_) {
    fonts_.restyle(appearance_);
  }
  colors_ = hudColors(appearance_.colors, HudSurface::Popup);
  if (auto *shown = host()) {
    shown->invalidate();
  }
}

void ApplicationMenu::stop() {
  stopped_ = true;
  close();
  checkIdle();
}

WindowHost *ApplicationMenu::host() {
  return session_ && !session_->opening && !session_->closing ? session_->host.get() : nullptr;
}

void ApplicationMenu::checkIdle() {
  if (!stopped_ || idled_ || !idle()) {
    return;
  }
  idled_ = true;
  if (options_.idle) {
    options_.idle();
  }
}

} // namespace desktop::ui::launcher
