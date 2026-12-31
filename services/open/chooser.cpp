/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File dialogs shown for programs
 *   Desktop Open Service
 **********************************************************/
#include "chooser.h"

#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cmath>
#include <iterator>
#include <keyboard.capnp.h>
#include <locale/locale.h>
#include <settings/state.h>
#include <utility>
#include <window.rpc.h>

namespace desktop::open {
namespace {
std::string rememberedFile() { return settings::state::file("Opener", Remembered::kFile); }

// Takes over the dialog a program made for the service to draw (Compositor.adopt), so the program
// can no longer draw it, read its input or lay anything over it, and what is copied, dragged or
// dropped there is the service's rather than the program's: the channel to draw it through, or an
// invalid one when it could not be taken over.
base::Async<base::Channel> adopt(base::Executor &executor, base::Channel dialog) {
  auto opened = co_await base::openService(executor, "windows");
  if (!opened.ok()) {
    base::logWarning("A file dialog could not be taken over, as the compositor is unavailable: "
                     "%ld.",
                     static_cast<long>(opened.status()));
    co_return base::Channel();
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(transport);
  transport.start();
  auto request = compositor.adoptRequest();
  request.handles.dialog = std::move(dialog);
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok()) {
    base::logWarning("A file dialog could not be taken over: %ld.",
                     static_cast<long>(answer.status()));
    co_return base::Channel();
  }
  co_return answer.handles.window.take();
}

// A JSON number, integer or not, or none for anything else.
std::optional<double> number(const settings::Value &value) {
  if (value.isInteger()) {
    return static_cast<double>(value.asInteger());
  }
  if (value.isNumber()) {
    return value.asNumber();
  }
  return std::nullopt;
}
} // namespace

void Remembered::recall() {
  read = true;
  settings::Value value;
  bool missing = false;
  settings::Diagnostic error;
  if (!settings::state::read(rememberedFile(), value, missing, error)) {
    if (!missing) {
      base::logWarning("What file dialogs remember was not read: %s", error.format().c_str());
    }
    return;
  }
  if (!value.isObject()) {
    return;
  }
  for (const auto &[key, member] : value.asObject()) {
    auto units = number(member);
    if (key == "width" && units && *units >= 1 && *units <= UINT16_MAX) {
      width = static_cast<uint32_t>(std::lround(*units));
    } else if (key == "height" && units && *units >= 1 && *units <= UINT16_MAX) {
      height = static_cast<uint32_t>(std::lround(*units));
    } else if (key == "columns" && member.isObject()) {
      for (const auto &[column, given] : member.asObject()) {
        if (auto wide = number(given); wide && *wide > 0) {
          columns[column] = static_cast<float>(*wide);
        }
      }
    }
  }
  if (!width || !height) {
    width = height = 0;
  }
}

void Remembered::keep() const {
  settings::Value::Object object;
  if (width && height) {
    object.emplace_back("width", settings::Value(static_cast<int64_t>(width)));
    object.emplace_back("height", settings::Value(static_cast<int64_t>(height)));
  }
  settings::Value::Object widths;
  for (const auto &[key, wide] : columns) {
    widths.emplace_back(key, settings::Value(static_cast<int64_t>(std::lround(wide))));
  }
  object.emplace_back("columns", settings::Value(std::move(widths)));
  settings::Diagnostic error;
  if (!settings::state::write(rememberedFile(), settings::Value(std::move(object)), error)) {
    base::logWarning("What file dialogs remember was not kept: %s", error.format().c_str());
  }
}

Chooser::Chooser(base::Executor &executor, Look &look, ui::files::FileDialog::Request request)
    : executor_(executor), look_(look), request_(std::move(request)), folders_(executor),
      previewer_(executor),
      dialog_(
          {.load =
               [this](std::string path, uint64_t asked) {
                 ui::files::load(executor_, host, dialog_.browser(), lifetime_, std::move(path),
                                 asked);
               },
           .search = [this](std::optional<ui::files::Query> query,
                            uint64_t asked) { search_.look(std::move(query), asked); },
           .home = "/Home",
           .preview = {.decode =
                           [this](std::string path, ui::files::Decoding decoding, uint64_t asked) {
                             ui::files::decode(previewer_, host, dialog_.preview().pane(),
                                               lifetime_, std::move(path), decoding, asked);
                           },
                       .stop = [this] { previewer_.stop(); },
                       .ask =
                           [this](uint64_t request, ui::files::Asking asking) {
                             ui::files::ask(previewer_, host, dialog_.preview().pane(), lifetime_,
                                            request, asking);
                           }},
           .outlined = [this] { folders_.outline(dialog_.browser()); },
           .menu = [this] { return organizer_.menu(commands_); },
           .popups =
               [this] {
                 std::vector<ui::Popup> popups;
                 if (organizer_.asking()) {
                   popups.push_back(organizer_.question());
                 }
                 return popups;
               },
           .notice = [this] { return organizer_.notice(); },
           .drag = true,
           .dropped =
               [this](ui::files::FileList files, std::string folder) {
                 organizer_.transfer(std::move(files), std::move(folder));
               },
           .renamed = [this](const std::string &path,
                             const std::string &name) { return organizer_.rename(path, name); },
           .resized = [this] { resized_ = true; }}),
      organizer_(executor, host, dialog_.browser(), lifetime_),
      search_(executor, host, dialog_.browser()), waiters_(executor),
      media_(executor,
             [this](window::MediaKey key) {
               if (!done_ && dialog_.preview().pane().press(key)) {
                 host.invalidate();
               }
             }),
      host(
          executor,
          [this] {
            if (auto playback = dialog_.preview().pane().media()) {
              media_.report(*playback);
            }
            return dialog_.view();
          },
          look.fonts, look.pictures, look.appearance.current().colors, hostOptions()) {
  commands_.declare([this] {
    auto commands = ui::files::commands(dialog_.browser());
    bool table = ui::names(host.tree().focus(), "files");
    commands.push_back(dialog_.preview().command(
        dialog_.browser(), table && !dialog_.confirming() && !organizer_.asking()));
    std::ranges::move(organizer_.history(!host.tree().textTarget(), dialog_.confirming()),
                      std::back_inserter(commands));
    std::ranges::move(organizer_.commands(table, dialog_.confirming()),
                      std::back_inserter(commands));
    return commands;
  });
  request_.chosen = [this](std::string path) { finish(std::move(path)); };
  request_.canceled = [this] { finish(std::nullopt); };
  dialog_.folderShown = [this](const std::string &folder) {
    folders_.follow(dialog_.browser(), folder);
  };
  dialog_.closed = [this] { folders_.stop(); };
  dialog_.showHidden(settings_.showHidden());
  // The region settings as they are when the dialog opens; a dialog is not open long.
  dialog_.conventions(locale::Locale::system());
  settings_.follow(executor, [this] {
    dialog_.showHidden(settings_.showHidden());
    host.invalidate();
  });
}

ui::WindowHost::Options Chooser::hostOptions() {
  ui::WindowHost::Options options;
  options.name = "file dialog";
  options.padding = 8;
  // Choosing here is what gives the program a file, so only the person may: nothing outside reaches
  // the dialog's controls.
  options.automation = false;
  // Escape closes the preview window, which never has the keyboard, and otherwise cancels, as it
  // does a declared dialog, unless a question of the dialog's is open, whose own Escape answers it,
  // the address bar or a name in the table is being edited, which it ends, or the search field is
  // open, which it closes; Backspace next, and
  // the commands' keys once the controls have had them. Focusing the dialog reads the clipboard
  // again, for what Paste offers.
  options.intercept = [this](const window::Event &event) {
    if (dialog_.preview().accept(event)) {
      host.invalidate();
      return true;
    }
    if ((event.kind == window::Input::kKey) &&
        (event.key == static_cast<uint16_t>(::Key::ESCAPE)) &&
        (event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE)) && !dialog_.confirming() &&
        !organizer_.asking() && !dialog_.browser().editing() && !dialog_.browser().narrowing() &&
        !ui::names(host.tree().focus(), "address")) {
      dialog_.cancel();
      return true;
    }
    if (shortcuts_.accept(dialog_.browser(), host.tree(), event)) {
      host.invalidate();
      return true;
    }
    organizer_.observe(event);
    return false;
  };
  options.commands = &commands_;
  // Closed from its frame, or gone with the window it was a dialog of.
  options.ended = [this](ui::WindowHost::End) { dialog_.cancel(); };
  return options;
}

base::Async<std::optional<std::string>> Chooser::run(base::Channel window) {
  if (!look_.opened) {
    look_.opened = look_.fonts.open(look_.appearance.current());
  }
  // Drawn only once the program that made it can no longer draw it or read what is typed there.
  auto adopted = co_await adopt(executor_, std::move(window));
  if (!look_.opened || !adopted.valid() || !co_await host.window().attach(std::move(adopted))) {
    base::logWarning("A file dialog could not be shown.");
    co_return std::nullopt;
  }
  // At the size a person last gave a file dialog, whichever program showed it.
  auto &remembered = look_.remembered;
  if (!remembered.read) {
    remembered.recall();
  }
  co_await host.window().setSize(
      remembered.width ? remembered.width : static_cast<uint32_t>(ui::files::FileDialog::kWidth),
      remembered.height ? remembered.height
                        : static_cast<uint32_t>(ui::files::FileDialog::kHeight));
  dialog_.browser().columnWidths(remembered.columns);

  auto save = request_.mode == ui::files::FileDialog::Mode::Save;
  dialog_.show(request_);
  if (!done_ && host.start()) {
    if (const auto *focused = host.tree().find(save ? "name" : "files")) {
      host.tree().focusOn(focused->id);
    }
    organizer_.readClipboard();
    host.invalidate();
  } else {
    finish(std::nullopt);
  }
  while (!done_) {
    co_await waiters_;
  }

  remember();
  lifetime_.cancel();
  folders_.stop();
  media_.stop();
  previewer_.stop();
  // A paste or delete under way is canceled. The program waits for it to end, and this service does
  // not.
  auto organized = organizer_.finish();
  auto searched = search_.finish();
  co_await host.drain();
  host.close();
  co_await organized;
  co_await searched;
  co_return std::move(chosen_);
}

void Chooser::stop() {
  if (!done_) {
    dialog_.cancel();
  }
  finish(std::nullopt);
}

void Chooser::remember() {
  auto &remembered = look_.remembered;
  bool changed = false;
  if (const auto &configuration = host.window().configuration();
      configuration.resized && configuration.width && configuration.height &&
      (configuration.width != remembered.width || configuration.height != remembered.height)) {
    remembered.width = configuration.width;
    remembered.height = configuration.height;
    changed = true;
  }
  if (resized_ && dialog_.browser().columnWidths() != remembered.columns) {
    remembered.columns = dialog_.browser().columnWidths();
    changed = true;
  }
  if (changed) {
    remembered.keep();
  }
}

void Chooser::finish(std::optional<std::string> chosen) {
  if (done_) {
    return;
  }
  done_ = true;
  chosen_ = std::move(chosen);
  waiters_.notify();
}
} // namespace desktop::open
