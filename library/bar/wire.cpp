/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bar items on the wire
 *   Desktop Bar Library
 **********************************************************/
#include "../window/status.h"
#include <bar/wire.h>
#include <cstdint>

namespace desktop::bar {
namespace {

// The enumerations are declared in the same order on both sides.
template <typename To, typename From> To as(From value) {
  return static_cast<To>(static_cast<uint16_t>(value));
}

void write(const Icon &icon, ::BarItem::Icon::Builder into) {
  into.setPicture(as<::BarItem::Picture>(icon.picture));
  into.setSet(icon.set.c_str());
  into.setName(icon.name.c_str());
  into.setValue(icon.value);
  into.setSupply(as<::BarItem::Supply>(icon.supply));
  into.setGraphed(icon.graphed);
  auto history = into.initHistory(static_cast<unsigned>(icon.history.size()));
  for (unsigned index = 0; index < history.size(); ++index) {
    history.set(index, icon.history[index]);
  }
  into.setSide(icon.side);
  into.setPixels(kj::arrayPtr(icon.pixels.data(), icon.pixels.size()));
}

Icon read(::BarItem::Icon::Reader from) {
  Icon icon{as<Picture>(from.getPicture()), from.getSet().cStr(), from.getName().cStr(),
            from.getValue(), as<Supply>(from.getSupply())};
  icon.graphed = from.getGraphed();
  for (auto value : from.getHistory()) {
    icon.history.push_back(value);
  }
  auto pixels = from.getPixels();
  if (auto side = from.getSide(); side && (side <= kMaximumPicture) &&
                                  (pixels.size() == size_t{side} * side * sizeof(uint32_t))) {
    icon.side = side;
    icon.pixels.assign(pixels.begin(), pixels.end());
  }
  return icon;
}

void write(const Entry &entry, ::BarItem::Entry::Builder into) {
  into.setIdentifier(entry.identifier.c_str());
  into.setLabel(entry.label.c_str());
  into.setDetail(entry.detail.c_str());
  into.setEnabled(entry.enabled);
  into.setMark(as<::BarItem::Mark>(entry.mark));
  into.setStays(entry.stays);
  switch (entry.kind) {
  case Entry::Kind::Action:
    into.setAction();
    break;
  case Entry::Kind::Separator:
    into.setSeparator();
    break;
  case Entry::Kind::Menu:
    into.setMenu(entry.menu.c_str());
    break;
  case Entry::Kind::Copy:
    into.setCopy(entry.value.c_str());
    break;
  case Entry::Kind::Link:
    into.setLink(entry.value.c_str());
    break;
  }
}

Entry read(::BarItem::Entry::Reader from) {
  Entry entry;
  entry.identifier = from.getIdentifier().cStr();
  entry.label = from.getLabel().cStr();
  entry.detail = from.getDetail().cStr();
  entry.enabled = from.getEnabled();
  entry.mark = as<Mark>(from.getMark());
  entry.stays = from.getStays();
  switch (from.which()) {
  case ::BarItem::Entry::ACTION:
    break;
  case ::BarItem::Entry::SEPARATOR:
    entry.kind = Entry::Kind::Separator;
    break;
  case ::BarItem::Entry::MENU:
    entry.kind = Entry::Kind::Menu;
    entry.menu = from.getMenu().cStr();
    break;
  case ::BarItem::Entry::COPY:
    entry.kind = Entry::Kind::Copy;
    entry.value = from.getCopy().cStr();
    break;
  case ::BarItem::Entry::LINK:
    entry.kind = Entry::Kind::Link;
    entry.value = from.getLink().cStr();
    break;
  }
  return entry;
}

void write(const Level &level, ::BarItem::Level::Builder into) {
  into.setName(level.name.c_str());
  into.setValue(level.value);
  into.setMinimum(level.minimum);
  into.setMaximum(level.maximum);
  into.setStep(level.step);
  into.setPage(level.page);
  into.setUnit(level.unit.c_str());
  auto toggles = into.initToggles(static_cast<unsigned>(level.toggles.size()));
  for (unsigned index = 0; index < toggles.size(); ++index) {
    const auto &toggle = level.toggles[index];
    toggles[index].setIdentifier(toggle.identifier.c_str());
    toggles[index].setLabel(toggle.label.c_str());
    toggles[index].setOn(toggle.on);
    toggles[index].setEnabled(toggle.enabled);
  }
  into.setChoicesName(level.choicesName.c_str());
  auto choices = into.initChoices(static_cast<unsigned>(level.choices.size()));
  for (unsigned index = 0; index < choices.size(); ++index) {
    const auto &choice = level.choices[index];
    choices[index].setIdentifier(choice.identifier.c_str());
    choices[index].setLabel(choice.label.c_str());
    choices[index].setEnabled(choice.enabled);
  }
  into.setChosen(level.chosen.c_str());
}

Level read(::BarItem::Level::Reader from) {
  Level level{from.getName().cStr(), from.getValue(), from.getMinimum(),     from.getMaximum(),
              from.getStep(),        from.getPage(),  from.getUnit().cStr(), {}};
  for (auto toggle : from.getToggles()) {
    level.toggles.push_back({toggle.getIdentifier().cStr(), toggle.getLabel().cStr(),
                             toggle.getOn(), toggle.getEnabled()});
  }
  level.choicesName = from.getChoicesName().cStr();
  for (auto choice : from.getChoices()) {
    level.choices.push_back(
        {choice.getIdentifier().cStr(), choice.getLabel().cStr(), choice.getEnabled()});
  }
  level.chosen = from.getChosen().cStr();
  return level;
}

} // namespace

void write(const State &state, ::BarItem::State::Builder into) {
  into.setShown(state.shown);
  into.setName(state.name.c_str());
  write(state.icon, into.initIcon());
  into.setTooltip(state.tooltip.c_str());
  auto popup = into.initPopup();
  switch (state.popup) {
  case Popup::None:
    popup.setNone();
    break;
  case Popup::Action:
    popup.setAction();
    break;
  case Popup::Menus: {
    auto menus = popup.initMenus(static_cast<unsigned>(state.menus.size()));
    for (unsigned index = 0; index < menus.size(); ++index) {
      const auto &menu = state.menus[index];
      menus[index].setIdentifier(menu.identifier.c_str());
      menus[index].setWidth(menu.width);
      menus[index].setRows(menu.rows);
      auto entries = menus[index].initEntries(static_cast<unsigned>(menu.entries.size()));
      for (unsigned row = 0; row < entries.size(); ++row) {
        write(menu.entries[row], entries[row]);
      }
    }
    break;
  }
  case Popup::Level:
    write(state.level, popup.initLevel());
    break;
  }
  auto notice = into.initNotice();
  notice.setMeter(state.notice.meter);
  notice.setText(state.notice.text.c_str());
  into.setAnnounced(state.announced);
  window::write(state.status, into.initStatus());
}

State read(::BarItem::State::Reader from) {
  State state;
  state.shown = from.getShown();
  state.name = from.getName().cStr();
  state.icon = read(from.getIcon());
  state.tooltip = from.getTooltip().cStr();
  auto popup = from.getPopup();
  switch (popup.which()) {
  case ::BarItem::State::Popup::NONE:
    break;
  case ::BarItem::State::Popup::ACTION:
    state.popup = Popup::Action;
    break;
  case ::BarItem::State::Popup::MENUS:
    state.popup = Popup::Menus;
    for (auto menu : popup.getMenus()) {
      Menu made{menu.getIdentifier().cStr(), {}, menu.getWidth(), menu.getRows()};
      for (auto entry : menu.getEntries()) {
        made.entries.push_back(read(entry));
      }
      state.menus.push_back(std::move(made));
    }
    break;
  case ::BarItem::State::Popup::LEVEL:
    state.popup = Popup::Level;
    state.level = read(popup.getLevel());
    break;
  }
  state.notice = {from.getNotice().getMeter(), from.getNotice().getText().cStr()};
  state.announced = from.getAnnounced();
  state.status = window::read(from.getStatus());
  return state;
}

void write(const Form &form, ::BarItem::Form::Builder into) {
  into.setIdentifier(form.identifier.c_str());
  into.setTitle(form.title.c_str());
  into.setSubmit(form.submit.c_str());
  into.setBusy(form.busy.c_str());
  into.setMessage(form.message.c_str());
  auto fields = into.initFields(static_cast<unsigned>(form.fields.size()));
  for (unsigned index = 0; index < fields.size(); ++index) {
    const auto &field = form.fields[index];
    auto builder = fields[index];
    builder.setIdentifier(field.identifier.c_str());
    builder.setLabel(field.label.c_str());
    builder.setUnless(field.unless.c_str());
    switch (field.kind) {
    case Field::Kind::Note:
      builder.setNote();
      break;
    case Field::Kind::Text: {
      auto text = builder.initText();
      text.setValue(field.text.c_str());
      text.setSecret(field.secret);
      text.setMinimum(field.minimum);
      text.setMaximum(field.maximum);
      break;
    }
    case Field::Kind::Check:
      builder.setCheck(field.check);
      break;
    }
  }
}

Form read(::BarItem::Form::Reader from) {
  Form form{from.getIdentifier().cStr(), from.getTitle().cStr(), {},
            from.getSubmit().cStr(),     from.getBusy().cStr(),  from.getMessage().cStr()};
  for (auto field : from.getFields()) {
    Field read;
    read.identifier = field.getIdentifier().cStr();
    read.label = field.getLabel().cStr();
    read.unless = field.getUnless().cStr();
    switch (field.which()) {
    case ::BarItem::Field::NOTE:
      break;
    case ::BarItem::Field::TEXT: {
      auto text = field.getText();
      read.kind = Field::Kind::Text;
      read.text = text.getValue().cStr();
      read.secret = text.getSecret();
      read.minimum = text.getMinimum();
      read.maximum = text.getMaximum();
      break;
    }
    case ::BarItem::Field::CHECK:
      read.kind = Field::Kind::Check;
      read.check = field.getCheck();
      break;
    }
    form.fields.push_back(std::move(read));
  }
  return form;
}

void write(const std::vector<Value> &values, ::capnp::List<::BarItem::Value>::Builder into) {
  for (unsigned index = 0; index < into.size() && index < values.size(); ++index) {
    const auto &value = values[index];
    into[index].setIdentifier(value.identifier.c_str());
    if (value.isText) {
      into[index].setText(value.text.c_str());
    } else {
      into[index].setCheck(value.check);
    }
  }
}

std::vector<Value> read(::capnp::List<::BarItem::Value>::Reader from) {
  std::vector<Value> values;
  for (auto value : from) {
    Value read{value.getIdentifier().cStr()};
    if (value.which() == ::BarItem::Value::TEXT) {
      read.text = value.getText().cStr();
    } else {
      read.isText = false;
      read.check = value.getCheck();
    }
    values.push_back(std::move(read));
  }
  return values;
}

} // namespace desktop::bar
