/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Terminal's popup menu
 *   Desktop Core Program
 **********************************************************/
#include "popupmenu.h"

#include <algorithm>
#include <base/log.h>
#include <cmath>
#include <ui/host.h>
#include <utility>

namespace desktop::terminal {

struct PopupMenu::Session {
  std::vector<Item> items;
  ui::Colors colors;
  std::unique_ptr<ui::WindowHost> host;
  ui::Lifetime lifetime;
  bool opening = true, closing = false;
};

PopupMenu::PopupMenu(base::Executor &executor, window::Window &owner,
                     const ui::Appearance &appearance)
    : executor_(executor), owner_(owner), appearance_(appearance) {}

PopupMenu::~PopupMenu() = default;

void PopupMenu::open(window::PopupArea anchor, std::vector<Item> items) {
  close();
  if (stopped_) {
    return;
  }
  if (!fonts_) {
    fonts_.emplace();
    if (!fonts_->open(appearance_)) {
      base::logWarning("The menu's font could not be opened.");
      fonts_.reset();
      return;
    }
    pictures_.emplace(ui::Pictures::installed());
  }

  session_ = std::make_unique<Session>();
  auto &session = *session_;
  session.items = std::move(items);
  session.colors = appearance_.colors;
  auto dismiss = [this, &session] {
    if (session_.get() == &session) {
      close();
    }
  };
  auto view = [&session, dismiss] {
    std::vector<ui::Element> rows;
    for (const auto &item : session.items) {
      // Closed first, so that what it does finds the window with the keyboard.
      rows.push_back(ui::menuItem(item.name, item.name,
                                  {session.lifetime.token(),
                                   [run = item.run, dismiss] {
                                     auto chosen = run;
                                     dismiss();
                                     chosen();
                                   }},
                                  item.enabled));
    }
    return ui::menu("menu", std::move(rows), {session.lifetime.token(), dismiss});
  };

  ui::WindowHost::Options options;
  options.name = "mark menu";
  options.padding = 0;
  // Losing focus closes it, as a press elsewhere does through the focus it moves, and so does the
  // compositor withdrawing it.
  options.intercept = [dismiss](const window::Event &event) {
    auto ends = event.kind == window::Input::kUnfocused || event.kind == window::Input::kClose;
    if (ends) {
      dismiss();
    }
    return ends;
  };
  options.ended = [dismiss](ui::WindowHost::End) { dismiss(); };
  session.host = std::make_unique<ui::WindowHost>(executor_, view, *fonts_, *pictures_,
                                                  session.colors, std::move(options));
  executor_.spawn(opening(session, anchor));
}

base::Task PopupMenu::opening(Session &session, window::PopupArea anchor) {
  std::vector<ui::Element> rows;
  for (const auto &item : session.items) {
    rows.push_back(ui::menuItem(item.name, item.name, {}, item.enabled));
  }
  auto menu = ui::menu("menu", std::move(rows));
  auto growth = fonts_->growth();
  auto *faces = fonts_->at(owner_.configuration().scale);
  auto width =
      ui::menuWidth(menu, [&](std::string_view text) { return faces ? faces->measure(text) : 0; });
  auto opened = co_await owner_.openPopup(
      session.host->window(), anchor, static_cast<uint32_t>(std::ceil(width)),
      static_cast<uint32_t>(std::ceil(ui::menuHeight(menu, growth))));
  session.opening = false;
  if (!opened || session.closing) {
    if (!opened && !session.closing) {
      base::logWarning("The mark's menu could not be opened.");
    }
    session.host->stop();
    session.host->close();
    forget(session);
    co_return;
  }
  (void)session.host->start();
}

void PopupMenu::close() {
  if (!session_) {
    return;
  }
  auto &session = *session_;
  session.closing = true;
  session.lifetime.cancel();
  session.host->stop();
  retiring_.push_back(std::move(session_));
  // One still opening is released by its open.
  if (!session.opening) {
    executor_.spawn(releasing(session));
  }
}

base::Task PopupMenu::releasing(Session &session) {
  co_await session.host->drain();
  session.host->close();
  forget(session);
}

void PopupMenu::forget(Session &session) {
  if (session_.get() == &session) {
    session_.reset();
  }
  std::erase_if(retiring_, [&](const auto &held) { return held.get() == &session; });
}

void PopupMenu::restyle() {
  close();
  if (fonts_) {
    fonts_->restyle(appearance_);
  }
}

void PopupMenu::stop() {
  stopped_ = true;
  close();
}

} // namespace desktop::terminal
