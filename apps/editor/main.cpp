#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/spawn.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem/view.h>
#include <open/instance.h>
#include <open/intent.h>
#include <open/recent.h>
#include <optional>
#include <settings/drafts.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <sys/exchange.h>
#include <sys/stat.h>
#include <text/utf8.h>
#include <ui/appearance.h>
#include <ui/draft.h>
#include <ui/editor/editor.h>
#include <ui/files/browser.h>
#include <ui/files/listing.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <ui/settings/window.h>
#include <unistd.h>
#include <window/restore.h>

// The Editor application: a window editing one text file. See apps/editor/README.md.
namespace desktop {
namespace {
// The most a file opened may hold; a larger one is refused rather than read whole.
constexpr size_t kLargest = 64 * 1024 * 1024;

// How a file wrote its lines, so saving writes them the same way: with CR LF, and after a UTF-8
// byte order mark. The document itself holds newlines alone.
struct Format {
  bool crlf = false;
  bool bom = false;
};

std::string decode(std::string bytes, Format &format) {
  format = {};
  if (bytes.starts_with("\xef\xbb\xbf")) {
    format.bom = true;
    bytes.erase(0, 3);
  }
  // Lines ending CR LF more often than LF alone mark the file as written that way.
  size_t crlf = 0, lf = 0;
  for (size_t at = 0; at < bytes.size(); ++at) {
    if (bytes[at] == '\n') {
      (at && bytes[at - 1] == '\r' ? crlf : lf) += 1;
    }
  }
  format.crlf = crlf && crlf >= lf;
  if (!format.crlf) {
    return bytes;
  }
  std::string text;
  text.reserve(bytes.size());
  for (size_t at = 0; at < bytes.size(); ++at) {
    if (bytes[at] == '\r' && at + 1 < bytes.size() && bytes[at + 1] == '\n') {
      continue;
    }
    text += bytes[at];
  }
  return text;
}
std::string encode(std::string_view text, const Format &format) {
  std::string bytes = format.bom ? "\xef\xbb\xbf" : "";
  bytes.reserve(text.size() + bytes.size());
  for (char c : text) {
    if (c == '\n' && format.crlf) {
      bytes += '\r';
    }
    bytes += c;
  }
  return bytes;
}

bool readFile(const std::string &path, std::string &bytes, int &error) {
  int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    error = errno;
    return false;
  }
  struct stat status{};
  if (::fstat(file, &status) == 0 && S_ISDIR(status.st_mode)) {
    ::close(file);
    error = EISDIR;
    return false;
  }
  if (status.st_size > static_cast<off_t>(kLargest)) {
    ::close(file);
    error = EFBIG;
    return false;
  }
  bytes.clear();
  char buffer[64 * 1024];
  for (;;) {
    auto got = ::read(file, buffer, sizeof(buffer));
    if (got < 0 && errno == EINTR) {
      continue;
    }
    if (got < 0) {
      error = errno;
      ::close(file);
      return false;
    }
    if (got == 0) {
      break;
    }
    bytes.append(buffer, static_cast<size_t>(got));
    if (bytes.size() > kLargest) {
      ::close(file);
      error = EFBIG;
      return false;
    }
  }
  ::close(file);
  return true;
}

// Writes all of `bytes` to a descriptor. False, with `error` set, if a write failed.
bool writeAll(int file, std::string_view bytes, int &error) {
  while (!bytes.empty()) {
    auto put = ::write(file, bytes.data(), bytes.size());
    if (put < 0 && errno == EINTR) {
      continue;
    }
    if (put <= 0) {
      error = put < 0 ? errno : EIO;
      return false;
    }
    bytes.remove_prefix(static_cast<size_t>(put));
  }
  return true;
}

// Saves the file so that a stop part way leaves it as it was or as saved, never half written: the
// program may be given only the file to write, not its folder, so there is no writing a copy
// beside it and renaming it over. It writes a draft beside the file instead and exchanges the two,
// which keeps the file's name, mode and identity (services/files.md#safe-saves). A volume without
// drafts has the file written in place.
bool writeFile(const std::string &path, std::string_view bytes, int &error) {
  int file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
  if (file < 0) {
    error = errno;
    return false;
  }

  auto done = [&](bool ok, int also = -1) {
    if (also >= 0) {
      ::close(also);
    }
    if ((::close(file) != 0) && ok) {
      error = errno;
      return false;
    }
    return ok;
  };

  int draft = ::fdraft(file);
  if (draft < 0) {
    if (errno != EOPNOTSUPP) {
      error = errno;
      return done(false);
    }
    if (::ftruncate(file, 0) != 0) {
      error = errno;
      return done(false);
    }
    return done(writeAll(file, bytes, error));
  }

  if (!writeAll(draft, bytes, error)) {
    return done(false, draft);
  }
  if ((::fexchange(file, draft) != 0) || (::fsync(file) != 0)) {
    error = errno;
    return done(false, draft);
  }
  return done(true, draft);
}

std::string reason(int error) {
  switch (error) {
  case ENOENT:
    return "it is not there";
  case EACCES:
  case EPERM:
    return "this window may not";
  case EISDIR:
    return "it is a folder";
  case EFBIG:
    return "it is larger than 64 MB";
  case ENOSPC:
    return "the volume is full";
  case EROFS:
    return "the volume is read-only";
  default:
    return std::strerror(error);
  }
}

// What the editor's settings domain says, as the view's options. See apps/editor/README.md.
ui::editor::Options optionsFrom(const settings::Store *store) {
  ui::editor::Options options;
  if (!store) {
    return options;
  }
  auto flag = [&](const char *key, bool &into) {
    if (const auto *value = store->get(key); value && value->isBoolean()) {
      into = value->asBoolean();
    }
  };
  auto number = [&](const char *key, unsigned &into) {
    if (const auto *value = store->get(key); value && value->isInteger()) {
      into = static_cast<unsigned>(std::clamp<int64_t>(value->asInteger(), 1, 16));
    }
  };
  if (const auto *keys = store->get("keys"); keys && keys->isString()) {
    const auto &name = keys->asString();
    options.keys = name == "vi"      ? ui::editor::Keys::Vi
                   : name == "emacs" ? ui::editor::Keys::Emacs
                                     : ui::editor::Keys::Standard;
  }
  flag("wrap", options.wrap);
  flag("lineNumbers", options.numbers);
  flag("highlightLine", options.highlightLine);
  flag("showWhitespace", options.whitespace);
  flag("expandTabs", options.expandTabs);
  flag("autoIndent", options.autoIndent);
  number("tabWidth", options.tabWidth);
  number("indentWidth", options.indentWidth);
  return options;
}

class Editor {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Editor &owner;
    explicit Work(Editor &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

public:
  struct Start {
    std::string path;
    uint32_t line = 0, column = 0;
    bool writable = true;

    // Whether it is read as it is on disk, without changes a window left unsaved.
    bool fresh = false;

    // The draft of the window it comes back to, if it does.
    std::string left;
  };

  Editor(base::Executor &executor, Start start, bool smoke)
      : executor_(executor), start_(std::move(start)), smoke_(smoke),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.current().colors,
            hostOptions()),
        dialog_(executor, host),
        draft_(executor, settings::drafts::directory("Editor"), [this] { return unsaved(); }),
        menu_(executor, host.window(), commands_, appearance_.current(),
              {.program = "Editor", .idle = [this] { stopIfIdle(); }}) {
    commands_.declare([this] { return commands(); });
    draft_.whenIdle([this] { stopIfIdle(); });
  }

  int result = 0;

  base::Task start() {
    Work held(*this);
    settings::Diagnostic error;
    settings_ = settings::domain::openApplication(error);
    if (!settings_) {
      base::logWarning("The editor's settings could not be read: %s.", error.format().c_str());
    }
    options_ = optionsFrom(settings_.get());
    ui::rebind(commands_, settings_.get(), "Editor");
    if (start_.left.empty() || !comeBack(start_.left)) {
      load(start_);
    }
    readUnsaved();
    auto named = title();
    auto opened = co_await host.window().open(named.c_str());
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
    // A change made in the settings window, or anywhere else, reaches the open document.
    if (settings_) {
      settings_->subscribe(
          "", [this](std::string_view, const settings::Value *, const settings::Value *) {
            if (running_) {
              options_ = optionsFrom(settings_.get());
              ui::rebind(commands_, settings_.get(), "Editor");
              host.invalidate();
            }
          });
      watcher_ = std::make_unique<settings::Watcher>(
          executor_, *settings_, settings::Roots{}, "apps.editor",
          [](const settings::Diagnostic &failure) {
            base::logWarning("The editor's settings were not reloaded: %s.",
                             failure.format().c_str());
          });
    }
    if (!host.start()) {
      co_return;
    }
    if (const auto *text = host.tree().find("text")) {
      host.tree().focusOn(text->id);
    }
    if (!start_.line) {
      start_.line = left_.line;
      start_.column = left_.column;
    }
    if (start_.line) {
      ui::editor::Editor::moveTo(host.tree(), "text", start_.line, start_.column);
    }
    if (!loaded_.empty()) {
      ui::editor::Editor::say(host.tree(), "text", std::exchange(loaded_, {}));
    }
    title_ = title();
    titled();
    readRecent();
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    dialog_.cancel();
    menu_.stop();
    watcher_.reset();
    draft_.stop();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return work_ == 0 && host.idle() && menu_.idle() && draft_.idle(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Editor";
    options.padding = 0;
    options.intercept = [this](const window::Event &event) {
      if (menu_.accept(event)) {
        return true;
      }
      // The computer stopping leaves no time for a question: what is not saved is kept as it is.
      if (event.kind == window::Input::kClose && event.stopping) {
        if (!std::exchange(leaving_, true)) {
          executor_.spawn(leave());
        }
        return true;
      }
      // Closing a changed document asks first, and asking again keeps the question.
      if (event.kind == window::Input::kClose) {
        if (!asking_) {
          guard(false, [this] { finish(); });
          host.invalidate();
        }
        return true;
      }
      return false;
    };
    options.commands = &commands_;
    options.handled = [this](const window::Event &event, bool) {
      if (event.kind == window::Input::kFocused) {
        readUnsaved();
      }
      titled();
      if (event.kind == window::Input::kUnfocused) {
        remember();
      }
      if (document_->revision() != kept_) {
        kept_ = document_->revision();
        draft_.changed();
      }
    };
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    // A relative path sent with Super+Shift+O is in the file's folder.
    options.plumbFolder = [this] { return folder(); };
    options.presented = [this] {
      if (smoke_) {
        stop();
      }
    };
    return options;
  }

  ui::Element view() {
    auto options = options_;
    options.owner = lifetime_.token();
    options.requested = [this](const ui::editor::Request &request) { requested(request); };
    auto root = ui::column("window", {ui::editor::view("text", document_, options)});
    root.width = ui::fill();
    root.height = ui::fill();
    if (asking_) {
      auto cancel = ui::Action{lifetime_.token(), [this] { asking_.reset(); }};
      auto question = ui::paragraph("question", "Save the changes to " + name() + "?");
      auto buttons = ui::row(
          "answer",
          {ui::spacer("gap"),
           ui::defaultButton("save", "Save", {lifetime_.token(), [this] { answer(true); }}),
           ui::button("discard", "Don't Save", {lifetime_.token(), [this] { answer(false); }}),
           ui::button("cancel", "Cancel", cancel)});
      auto dialog = ui::dialog("save-changes", "Editor",
                               ui::column("asking", {std::move(question), std::move(buttons)}), 380,
                               80 + 3 * fonts_.growth(), cancel);
      dialog.focus = true;
      dialog.escape = true;
      root.popups.push_back(std::move(dialog));
    }
    return root;
  }

  // The window's commands: the file commands, with the recent documents in a submenu; how the text
  // is shown, and the keys in a submenu; and the settings. See apps/editor/README.md#commands.
  std::vector<ui::Command> commands() {
    using Kind = ui::editor::Request::Kind;
    auto chord = [](std::string_view text) { return ui::Chord::parse(text).value_or(ui::Chord()); };
    std::vector<ui::Command> commands;
    auto request = [this](Kind kind) { return [this, kind] { requested({kind}); }; };
    commands.push_back(
        {.id = "new", .title = "New", .chord = chord("Super+N"), .run = request(Kind::New)});
    commands.push_back({.id = "open",
                        .title = "Open\u2026",
                        .chord = chord("Super+O"),
                        .run = request(Kind::Open)});
    // The recent documents, numbered as a File menu lists them, which the Open service gives this
    // program as it lists them. See apps/editor/README.md#recent-documents.
    for (size_t index = 0; index < std::min(recent_.size(), kRecentShown); ++index) {
      const auto &path = recent_[index].path;
      commands.push_back({.id = "recent-" + std::to_string(index + 1),
                          .title = std::to_string(index + 1) + " " + ui::files::leaf(path),
                          .menu = "Open Recent",
                          .keywords = {"recent", "open recent", path},
                          .run = [this, path] { requested({.kind = Kind::Open, .path = path}); }});
    }
    if (!recent_.empty()) {
      commands.push_back({.id = "clear-recent",
                          .title = "Clear Recent Documents",
                          .menu = "Open Recent",
                          .separated = true,
                          .keywords = {"recent", "forget"},
                          .run = [this] { clearRecent(); }});
    }
    // What windows that ended without saving left. See apps/editor/README.md#unsaved-changes.
    for (size_t index = 0; index < std::min(leftBehind_.size(), kUnsavedShown); ++index) {
      const auto &draft = leftBehind_[index];
      std::vector<std::string> keywords{"unsaved", "recover", "draft"};
      if (auto of = textOf(draft.about, "path"); !of.empty()) {
        keywords.push_back(std::move(of));
      }
      commands.push_back({.id = "unsaved-" + std::to_string(index + 1),
                          .title = std::to_string(index + 1) + " " + textOf(draft.about, "title"),
                          .menu = "Open Unsaved",
                          .keywords = std::move(keywords),
                          .run = [this, id = draft.id] {
                            guard(false, [this, id] { openUnsaved(id); });
                            host.invalidate();
                          }});
    }
    commands.push_back(
        {.id = "save", .title = "Save", .chord = chord("Super+S"), .run = request(Kind::Save)});
    commands.push_back({.id = "save-as",
                        .title = "Save As\u2026",
                        .chord = chord("Super+Shift+S"),
                        .run = request(Kind::SaveAs)});
    commands.push_back({.id = "revert",
                        .title = "Revert",
                        .keywords = {"reload"},
                        .enabled = !path_.empty(),
                        .run = request(Kind::Revert)});
    commands.push_back(
        {.id = "close", .title = "Close", .chord = chord("Super+W"), .run = request(Kind::Close)});
    commands.push_back({.id = "wrap",
                        .title = "Wrap Long Lines",
                        .separated = true,
                        .keywords = {"word wrap"},
                        .checked = options_.wrap,
                        .run = [this] { saveSetting("wrap", settings::Value(!options_.wrap)); }});
    commands.push_back(
        {.id = "numbers",
         .title = "Line Numbers",
         .keywords = {"gutter", "show", "hide"},
         .checked = options_.numbers,
         .run = [this] { saveSetting("lineNumbers", settings::Value(!options_.numbers)); }});
    auto keys = [&](ui::editor::Keys keys, const char *value, std::string title) {
      commands.push_back(
          {.id = std::string("keys-") + value,
           .title = std::move(title),
           .menu = "Keys",
           .keywords = {"keys", "keyboard", "bindings", value},
           .checked = options_.keys == keys,
           .radio = true,
           .run = [this, value] { saveSetting("keys", settings::Value(std::string(value))); }});
    };
    keys(ui::editor::Keys::Standard, "standard", "Standard Keys");
    keys(ui::editor::Keys::Vi, "vi", "vi Keys");
    keys(ui::editor::Keys::Emacs, "emacs", "Emacs Keys");
    commands.push_back({.id = "settings",
                        .title = "Settings",
                        .separated = true,
                        .keywords = {"preferences", "tabs", "indent"},
                        .chord = ui::Chord::request(','),
                        .run = [this] { showSettings(); }});
    return commands;
  }

  // How many recent documents, and how many unsaved ones, the commands list.
  static constexpr size_t kRecentShown = 9;
  static constexpr size_t kUnsavedShown = 9;

  // Reads the recent documents again, as Open Recent lists them, once one may have joined them.
  void readRecent() {
    if (running_) {
      executor_.spawn(recentRead());
    }
  }
  base::Task recentRead() {
    Work held(*this);
    auto found = co_await desktop::open::recentDocuments(executor_);
    if (!running_ || (found == recent_)) {
      co_return;
    }
    recent_ = std::move(found);
    commands_.refresh();
    host.invalidate();
  }
  void clearRecent() { executor_.spawn(recentCleared()); }
  base::Task recentCleared() {
    Work held(*this);
    if (!co_await desktop::open::forgetRecent(executor_, {})) {
      say("The recent documents could not be cleared.");
      co_return;
    }
    if (running_) {
      recent_.clear();
      commands_.refresh();
      say("Recent documents cleared.");
    }
  }

  // Keeps a setting for every Editor window, which the watcher then brings to this one.
  void saveSetting(const char *key, settings::Value value) {
    if (!settings_) {
      return;
    }
    settings::Diagnostic error;
    if (!settings_->set(key, std::move(value), error) || !settings_->save(error)) {
      base::logError("The setting %s was not saved: %s", key, error.format().c_str());
      return;
    }
    options_ = optionsFrom(settings_.get());
    host.invalidate();
  }

  // Editor --settings, in a process of its own, so it stays open when this window closes.
  void showSettings() {
    const char *self = *base::programPath() ? base::programPath() : "Editor";
    const char *arguments[] = {"Editor", "--settings"};
    base::SpawnRequest request;
    request.name = self;
    request.arguments = arguments;
    request.argumentCount = 2;
    uint64_t id = 0;
    if (base::spawn(request, &id) != 0) {
      base::logError("The editor's settings window could not be opened.");
    }
  }

  // ---- Requests ----

  void requested(const ui::editor::Request &request) {
    using Kind = ui::editor::Request::Kind;
    switch (request.kind) {
    case Kind::Save:
      if (request.path.empty() && !path_.empty() && writable_) {
        save(path_, request.close);
      } else {
        saveAs(request.path, request.close);
      }
      break;
    case Kind::SaveAs:
      saveAs(request.path, request.close);
      break;
    case Kind::Open:
      guard(request.force, [this, path = request.path] { open(path); });
      break;
    case Kind::New:
      guard(request.force, [this] {
        document_->reset({});
        path_.clear();
        format_ = {};
        writable_ = true;
        draft_.discard();
        titled();
      });
      break;
    case Kind::Revert:
      if (!path_.empty()) {
        guard(request.force, [this] {
          Start reopened{path_};
          reopened.fresh = true;
          load(reopened);
          say(std::exchange(loaded_, {}));
        });
      }
      break;
    case Kind::Close:
      guard(request.force, [this] { finish(); });
      break;
    }
    host.invalidate();
  }

  // Runs `then` once changes are saved, or let go, or at once when there are none.
  void guard(bool force, std::function<void()> then) {
    if (force || !document_->modified()) {
      then();
      return;
    }
    asking_ = Asking{std::move(then)};
  }
  void answer(bool saving) {
    auto asking = std::exchange(asking_, std::nullopt);
    if (!asking) {
      return;
    }
    if (!saving) {
      asking->then();
      return;
    }
    after_ = std::move(asking->then);
    if (!path_.empty() && writable_) {
      save(path_, false);
    } else {
      saveAs({}, false);
    }
  }

  // ---- Files ----

  std::string name() const { return path_.empty() ? "Untitled" : ui::files::leaf(path_); }
  std::string folder() const {
    if (!path_.empty()) {
      return ui::files::parent(path_);
    }
    char cwd[1024];
    return getcwd(cwd, sizeof(cwd)) ? std::string(cwd) : std::string("/");
  }
  std::string resolve(const std::string &path) const {
    return ui::files::normalize(path, folder());
  }

  // Reads a file into the document, or in place of what it holds, the changes a window that ended
  // left unsaved. One that is not there starts empty under its name, as vi starts a new file.
  void load(const Start &opening) {
    if (opening.path.empty()) {
      return;
    }
    if (!opening.fresh && loadUnsaved(opening)) {
      return;
    }
    std::string bytes;
    int error = 0;
    if (!readFile(opening.path, bytes, error)) {
      if (error == ENOENT) {
        document_->reset({});
        draft_.discard();
        path_ = opening.path;
        format_ = {};
        writable_ = opening.writable;
        loaded_ = "\"" + name() + "\" is a new file";
        return;
      }
      loaded_ = "Could not open " + ui::files::leaf(opening.path) + ": " + reason(error);
      return;
    }
    document_->reset(decode(std::move(bytes), format_));
    draft_.discard();
    path_ = opening.path;
    writable_ = opening.writable;
    auto lines = document_->lines() - (document_->text().ends_with('\n') ? 1 : 0);
    loaded_ = "\"" + name() + "\" " + std::to_string(lines) + (lines == 1 ? " line" : " lines") +
              (format_.crlf ? " [CR LF]" : "");
  }

  // ---- Unsaved changes ----
  //
  // What a person has not saved is kept as they type, so that the computer stopping or the program
  // ending loses at most the last few seconds. See apps/editor/README.md#unsaved-changes.

  static std::string textOf(const settings::Value &about, std::string_view key) {
    const auto *value = about.find(key);
    return value && value->isString() ? value->asString() : std::string();
  }
  static bool flagOf(const settings::Value &about, std::string_view key) {
    const auto *value = about.find(key);
    return value && value->isBoolean() && value->asBoolean();
  }
  static uint32_t numberOf(const settings::Value &about, std::string_view key) {
    const auto *value = about.find(key);
    return value && value->isInteger()
               ? static_cast<uint32_t>(std::clamp<int64_t>(value->asInteger(), 0, UINT32_MAX))
               : 0;
  }

  // How the menu names a document that has no file: by its first line with anything in it.
  std::string firstWords() const {
    constexpr size_t kLines = 20, kLength = 40;
    for (size_t line = 0; line < std::min(document_->lines(), kLines); ++line) {
      auto start = document_->lineStart(line);
      auto text = document_->text(start, std::min(document_->lineEnd(line), start + 4 * kLength));
      auto first = text.find_first_not_of(" \t");
      if (first == std::string::npos) {
        continue;
      }
      text.erase(0, first);
      if (text.size() > kLength) {
        auto end = kLength;
        while (end && (static_cast<uint8_t>(text[end]) & 0xc0) == 0x80) {
          --end;
        }
        text = text.substr(0, end) + "\u2026";
      }
      auto plain = desktop::text::valid(text) && std::ranges::none_of(text, [](char character) {
                     return static_cast<uint8_t>(character) < 0x20;
                   });
      return plain ? "Untitled: " + text : "Untitled";
    }
    return "Untitled";
  }

  // What this window would lose, for its draft: nothing while everything is saved.
  std::optional<settings::drafts::Draft> unsaved() {
    if (!document_->modified()) {
      return std::nullopt;
    }
    settings::Value about(settings::Value::Object{});
    about.set("title", settings::Value(path_.empty() ? firstWords() : name()));
    about.set("path", settings::Value(path_));
    about.set("writable", settings::Value(writable_));
    about.set("crlf", settings::Value(format_.crlf));
    about.set("bom", settings::Value(format_.bom));
    if (const auto *text = host.tree().find("text")) {
      auto [line, column] = ui::editor::Editor::place(*text);
      about.set("line", settings::Value(static_cast<int64_t>(line)));
      about.set("column", settings::Value(static_cast<int64_t>(column)));
    }
    return settings::drafts::Draft{std::move(about), document_->text()};
  }

  // Shows a draft in place of the document, as changes not saved to the file it is of.
  void restore(const settings::drafts::Draft &draft) {
    path_ = textOf(draft.about, "path");
    writable_ = path_.empty() || flagOf(draft.about, "writable");
    format_ = {.crlf = flagOf(draft.about, "crlf"), .bom = flagOf(draft.about, "bom")};
    left_ = {.path = path_,
             .line = numberOf(draft.about, "line"),
             .column = numberOf(draft.about, "column")};
    document_->reset(draft.text);
    document_->unsaved();
    kept_ = document_->revision();
    loaded_ = "\"" + name() + "\" has unsaved changes";
  }

  // Shows what the window this one comes back to had not saved, whose draft `id` is this window's
  // from here on. False when there is none, and what is on disk is shown.
  bool comeBack(const std::string &id) {
    std::optional<settings::drafts::Draft> found;
    if (draft_.take(id, found) && found) {
      restore(*found);
      return true;
    }
    start_.fresh = true;
    return false;
  }

  // Tells the compositor what the window comes back to: its file, at the line it is at, and its
  // draft, whose name the window has too. Done as the file changes and as the window loses the
  // keyboard, since telling it of every move of the caret would write a file each time.
  void remember() {
    window::Restore restore{.id = draft_.id()};
    if (!path_.empty()) {
      window::RestoreFile file{path_};
      if (const auto *text = host.tree().find("text")) {
        auto [line, column] = ui::editor::Editor::place(*text);
        file.line = static_cast<uint32_t>(line);
        file.column = static_cast<uint32_t>(column);
      }
      restore.files.push_back(std::move(file));
    }
    host.setRestore(std::move(restore));
  }

  // Shows the changes to the file `opening` names that a window left, if one did.
  bool loadUnsaved(const Start &opening) {
    for (const auto &draft : settings::drafts::list(settings::drafts::directory("Editor"))) {
      if (draft.held || !filesystem::view::same(textOf(draft.about, "path"), opening.path)) {
        continue;
      }
      std::optional<settings::drafts::Draft> found;
      if (draft_.take(draft.id, found) && found) {
        restore(*found);
        return true;
      }
    }
    return false;
  }

  // Shows the draft the menu listed as `id`.
  void openUnsaved(const std::string &id) {
    std::optional<settings::drafts::Draft> found;
    if (!draft_.take(id, found) || !found) {
      say("The unsaved changes are open in another window or gone");
      readUnsaved();
      return;
    }
    restore(*found);
    ui::editor::Editor::moveTo(host.tree(), "text", std::max(left_.line, 1u), left_.column);
    say(std::exchange(loaded_, {}));
    readUnsaved();
    titled();
  }

  // Finds what windows that have gone left unsaved, forgetting what is older than kUnsavedKept.
  void readUnsaved() {
    auto now = static_cast<int64_t>(::time(nullptr));
    auto directory = settings::drafts::directory("Editor");
    auto found = settings::drafts::list(directory);
    std::erase_if(found, [&](const settings::drafts::Listed &draft) {
      if (!draft.held && (draft.written < now - kUnsavedKept)) {
        settings::drafts::Hold::take(directory, draft.id).remove();
        return true;
      }
      return draft.held;
    });
    leftBehind_ = std::move(found);
    commands_.refresh();
  }

  // Closes the window with nothing left to keep.
  void finish() {
    draft_.discard();
    stop();
  }

  // Closes the window as the computer stops, with what is not saved kept.
  base::Task leave() {
    Work held(*this);
    (void)co_await draft_.keep();
    stop();
  }

  // Opens a file in this window: one named, or one chosen in the Open dialog, which it falls back
  // on when the one named cannot be read, as when the window may not see it.
  void open(std::string named) {
    if (!named.empty()) {
      auto path = resolve(named);
      std::string bytes;
      int error = 0;
      if (readFile(path, bytes, error) || error == ENOENT) {
        load({path});
        say(std::exchange(loaded_, {}));
        titled();
        return;
      }
      if (error != EACCES && error != EPERM) {
        say("Could not open " + named + ": " + reason(error));
        return;
      }
    }
    ui::files::SystemFileDialog::Request request;
    request.mode = ui::files::FileDialog::Mode::Open;
    request.path = named.empty() ? folder() : resolve(named);
    request.chosen = [this](ui::files::SystemFileDialog::Chosen chosen) {
      load({chosen.path});
      say(std::exchange(loaded_, {}));
      titled();
      readRecent();
      host.invalidate();
    };
    dialog_.show(std::move(request));
  }

  // Writes the document to `path`, which the person chose in the Save dialog when `chosen`.
  bool save(const std::string &path, bool closing, bool chosen = false) {
    int error = 0;
    auto text = document_->text();
    if (!writeFile(path, encode(text, format_), error)) {
      // A file this window may not write can still be saved where the person chooses, unless they
      // just chose it.
      if (!chosen && (error == EACCES || error == EPERM || error == EROFS)) {
        saveAs(path, closing);
        return false;
      }
      say("Could not save " + ui::files::leaf(path) + ": " + reason(error));
      after_ = nullptr;
      return false;
    }
    path_ = path;
    writable_ = true;
    document_->saved();
    draft_.discard();
    auto lines = document_->lines() - (text.ends_with('\n') ? 1 : 0);
    say("\"" + name() + "\" " + std::to_string(lines) + (lines == 1 ? " line" : " lines") +
        " written");
    titled();
    if (auto then = std::exchange(after_, nullptr)) {
      then();
    }
    if (closing) {
      finish();
    }
    return true;
  }

  // Saves where a path names, or where the person chooses in the Save dialog, which starts there.
  void saveAs(std::string named, bool closing) {
    if (!named.empty()) {
      // A file this window can write, or make, is saved without asking.
      auto path = resolve(named);
      bool exists = ::access(path.c_str(), F_OK) == 0;
      if (exists ? ::access(path.c_str(), W_OK) == 0
                 : ::access(ui::files::parent(path).c_str(), W_OK) == 0) {
        save(path, closing);
        return;
      }
    }
    ui::files::SystemFileDialog::Request request;
    request.mode = ui::files::FileDialog::Mode::Save;
    auto start = named.empty() ? path_ : resolve(named);
    request.path = start.empty() ? folder() : start;
    request.name = start.empty() ? "Untitled.txt" : ui::files::leaf(start);
    request.chosen = [this, closing](ui::files::SystemFileDialog::Chosen chosen) {
      save(chosen.path, closing, true);
      readRecent();
      host.invalidate();
    };
    request.canceled = [this] { after_ = nullptr; };
    request.refused = [this] {
      after_ = nullptr;
      say("Not saved: changing the file was not allowed");
      host.invalidate();
    };
    dialog_.show(std::move(request));
  }

  void say(std::string message) {
    if (!message.empty()) {
      ui::editor::Editor::say(host.tree(), "text", std::move(message));
      host.invalidate();
    }
  }

  // The window is titled with the file's name, marked while it has changes not saved.
  std::string title() const { return (document_->modified() ? "*" : "") + name(); }
  void titled() {
    if (!running_) {
      return;
    }
    if (auto kept = draft_.id() + path_; kept != remembered_) {
      remembered_ = std::move(kept);
      remember();
    }
    auto wanted = title();
    if (wanted == title_) {
      return;
    }
    title_ = wanted;
    host.perform([this, wanted] { return host.window().setTitle(wanted); });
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

  struct Asking {
    std::function<void()> then;
  };

  base::Executor &executor_;
  Start start_;
  bool smoke_ = false;
  bool running_ = true;
  unsigned work_ = 0;
  ui::Lifetime lifetime_;
  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  ui::editor::Options options_;

  std::shared_ptr<ui::editor::Document> document_ = std::make_shared<ui::editor::Document>();
  std::string path_;
  Format format_;
  bool writable_ = true;
  std::string loaded_;
  std::string title_;
  std::optional<Asking> asking_;
  std::function<void()> after_;
  ui::Commands commands_;

public:
  ui::WindowHost host;

private:
  ui::files::SystemFileDialog dialog_;

  // What is not saved, kept as it is typed; the text's revision it last heard of; and where a
  // person was in the draft last read back.
  ui::Draft draft_;
  // The draft's name and the file as remember last told them.
  std::string remembered_;
  uint64_t kept_ = 0;
  Start left_;
  bool leaving_ = false;

  // What windows that have gone left unsaved, the latest first, and how long one is kept, in
  // seconds.
  std::vector<settings::drafts::Listed> leftBehind_;
  static constexpr int64_t kUnsavedKept = 30 * 24 * 60 * 60;

  ui::launcher::ApplicationMenu menu_;
  // This application's recent documents, most recent first, as the Open service last listed them.
  std::vector<desktop::open::RecentFile> recent_;
};

// Editor --settings [--smoke]: the editor's settings window, a form over its own domain.
int settingsWindow(bool smoke) {
  settings::Diagnostic error;
  auto store = settings::domain::openApplication(error);
  if (!store) {
    base::logError("The editor's settings could not be read: %s.", error.format().c_str());
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  settings::Registry registry;
  registry.adopt("apps.editor", std::move(store));
  settings::FormWindow window(executor, std::move(registry),
                              {.name = "Editor Settings", .smoke = smoke});
  executor.spawn(window.start());
  executor.run();
  window.stop();
  executor.drain();
  window.close();
  return window.result;
}

// What the window starts with: the file it was opened with, at the line the opening named, or one
// named on the command line, relative to the working directory, or nothing.
Editor::Start starting(const char *named) {
  auto left = open::restoring();
  if (auto intent = open::takeIntent(); intent && !intent->files.empty()) {
    const auto &file = intent->files.front();
    return {file.path, file.line, file.column, file.write, false, std::move(left)};
  }
  if (!left.empty()) {
    return {.left = std::move(left)};
  }
  if (!named) {
    return {};
  }
  char cwd[1024];
  std::string base = getcwd(cwd, sizeof(cwd)) ? cwd : "/";
  return {ui::files::normalize(named, base)};
}
} // namespace

// Editor [--smoke] [file] | Editor --settings [--smoke]
int run(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--settings") == 0) {
    return settingsWindow(argc > 2 && std::strcmp(argv[2], "--smoke") == 0);
  }
  bool smoke = false;
  const char *named = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (!named && argv[i][0] != '-') {
      named = argv[i];
    } else {
      std::fprintf(stderr, "Usage: Editor [--smoke] [file]\n       Editor --settings\n");
      return 1;
    }
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Editor application(executor, starting(named), smoke);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Editor did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop

int main(int argc, char **argv, char **) { return desktop::run(argc, argv); }
