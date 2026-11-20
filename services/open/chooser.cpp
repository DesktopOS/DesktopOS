/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File dialogs shown for programs
 *   Desktop Open Service
 **********************************************************/
#include "chooser.h"

#include <base/log.h>
#include <keyboard.capnp.h>
#include <locale/locale.h>
#include <utility>

namespace desktop::open {

Chooser::Chooser(base::Executor &executor, Look &look, ui::files::FileDialog::Request request)
    : executor_(executor), look_(look), request_(std::move(request)), folders_(executor),
      previewer_(executor),
      dialog_(
          [this](std::string path, uint64_t asked) {
            ui::files::load(executor_, host, dialog_.browser(), lifetime_, std::move(path), asked);
          },
          "/Home",
          {.decode =
               [this](std::string path, ui::files::Decoding decoding, uint64_t asked) {
                 ui::files::decode(previewer_, host, dialog_.preview().pane(), lifetime_,
                                   std::move(path), decoding, asked);
               },
           .stop = [this] { previewer_.stop(); },
           .ask =
               [this](uint64_t request, ui::files::Asking asking) {
                 ui::files::ask(previewer_, host, dialog_.preview().pane(), lifetime_, request,
                                asking);
               }}),
      waiters_(executor), host(
                              executor, [this] { return dialog_.view(); }, look.fonts,
                              look.pictures, look.appearance.current().colors, hostOptions()) {
  commands_.declare([this] {
    auto commands = ui::files::commands(dialog_.browser());
    commands.push_back(
        dialog_.preview().command(dialog_.browser(), ui::names(host.tree().focus(), "files")));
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
  // does a declared dialog, unless a question of the dialog's is open, whose own Escape answers it;
  // Backspace next, and the commands' keys once the controls have had them.
  options.intercept = [this](const window::Event &event) {
    if (dialog_.preview().accept(event)) {
      host.invalidate();
      return true;
    }
    if ((event.kind == window::Input::kKey) &&
        (event.key == static_cast<uint16_t>(::Key::ESCAPE)) &&
        (event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE)) && !dialog_.confirming()) {
      dialog_.cancel();
      return true;
    }
    if (shortcuts_.accept(dialog_.browser(), host.tree(), event)) {
      host.invalidate();
      return true;
    }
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
  if (!look_.opened || !co_await host.window().attach(std::move(window))) {
    base::logWarning("A file dialog could not be shown.");
    co_return std::nullopt;
  }
  co_await host.window().setSize(static_cast<uint32_t>(ui::files::FileDialog::kWidth),
                                 static_cast<uint32_t>(ui::files::FileDialog::kHeight));

  auto save = request_.mode == ui::files::FileDialog::Mode::Save;
  dialog_.show(request_);
  if (!done_ && host.start()) {
    if (const auto *focused = host.tree().find(save ? "name" : "files")) {
      host.tree().focusOn(focused->id);
    }
    host.invalidate();
  } else {
    finish(std::nullopt);
  }
  while (!done_) {
    co_await waiters_;
  }

  lifetime_.cancel();
  folders_.stop();
  previewer_.stop();
  co_await host.drain();
  host.close();
  co_return std::move(chosen_);
}

void Chooser::stop() {
  if (!done_) {
    dialog_.cancel();
  }
  finish(std::nullopt);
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
