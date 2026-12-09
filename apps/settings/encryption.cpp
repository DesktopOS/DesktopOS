/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Encryption page
 *   Desktop Applications
 **********************************************************/
#include "encryption.h"
#include <base/registry.h>
#include <base/rpc/client.h>
#include <chrono>
#include <lock.capnp.h>
#include <lock.rpc.h>
#include <settings/pages.h>
#include <ui/host.h>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

namespace desktop::settings {
namespace {

std::string describe(SystemCallError status) {
  return "error " + std::to_string(static_cast<long>(status)) + ".";
}

// How far a conversion has got, as a whole percentage of the objects gone over.
std::string percent(uint64_t done, uint64_t total) {
  return std::to_string(total ? (done * 100) / total : 0) + "%";
}
} // namespace

Form::Page EncryptionPage::page() {
  return {.name = std::string(pages::kEncryption.name),
          .heading = std::string(pages::kEncryption.heading),
          .view = [this] { return view(); },
          .shown = [this] { perform(Action::kNone); },
          .status = [this] { return status_; }};
}

void EncryptionPage::stop() {
  stopped_ = true;
  if (timed_) {
    (void)timer_.cancel();
  }
}

std::string EncryptionPage::state(const Volume &volume) {
  if (volume.locked) {
    return "Locked";
  }
  if (volume.converting) {
    auto doing = !volume.from  ? "Being encrypted, "
                 : !volume.key ? "Being decrypted, "
                               : "Getting a new key, ";
    auto stopped = volume.stopped.empty() ? std::string() : "; stopped: " + volume.stopped;
    return doing + percent(volume.done, volume.total) + stopped;
  }
  return volume.key ? "Encrypted" : "Not encrypted";
}

std::vector<ui::Element> EncryptionPage::view() {
  using namespace ui;
  std::vector<Element> sections;
  if (!loaded_) {
    return sections;
  }

  const Volume *user = nullptr;
  for (const auto &volume : volumes_) {
    user = volume.user ? &volume : user;
  }

  std::vector<Element> files;
  files.push_back(label("encryption-files", "Your files", LabelStyle::Heading));
  if (!user) {
    files.push_back(label("encryption-none", "There is no user volume.", LabelStyle::Secondary));
  } else {
    files.push_back(label("encryption-state", user->label + ": " + state(*user)));
    auto idle = !busy_ && !user->locked && !user->converting;
    std::vector<Element> buttons;
    auto add = [&](const char *key, const char *name, const char *tip, Action action) {
      auto made = button(key, name, {lifetime_.token(), [this, action] { perform(action); }}, idle);
      made.tooltip = tip;
      buttons.push_back(std::move(made));
    };
    if (!user->key) {
      add("encryption-encrypt", "Encrypt...",
          "Encrypts your files where they are, in the background, under your password. Without "
          "one, sets it, and shows a recovery key once.",
          Action::kEncrypt);
    } else {
      add("encryption-rekey", "New Key...",
          "Writes your files again under a new key, in the background, for when your password or "
          "recovery key may have been seen.",
          Action::kRekey);
      add("encryption-decrypt", "Decrypt...",
          "Decrypts your files where they are, in the background.", Action::kDecrypt);
    }
    add("encryption-password", "Password...",
        "Sets or changes the password that unlocks the session and your files.", Action::kPassword);
    files.push_back(row("encryption-buttons", std::move(buttons)));
  }
  sections.push_back(column("encryption-user", std::move(files)));

  // Others, which `lock` converts.
  std::vector<Element> others;
  for (size_t index = 0; index < volumes_.size(); ++index) {
    const auto &volume = volumes_[index];
    if (volume.user) {
      continue;
    }
    if (others.empty()) {
      auto heading = label("encryption-others", "Other volumes", LabelStyle::Heading);
      heading.tooltip = "lock encrypt, decrypt and rekey convert another volume, under its own "
                        "password.";
      others.push_back(std::move(heading));
    }
    others.push_back(label("encryption-volume-" + std::to_string(index),
                           volume.label + " (" + volume.target + "): " + state(volume)));
  }
  if (!others.empty()) {
    sections.push_back(column("encryption-other", std::move(others)));
  }
  return sections;
}

void EncryptionPage::perform(Action action) {
  if (!host_ || busy_ || stopped_) {
    return;
  }
  busy_ = true;
  host_->perform([this, action] { return run(action); });
}

base::Async<bool> EncryptionPage::run(Action action) {
  // The Lock service asks the person, on the trusted path, and answers once they have.
  if (action != Action::kNone) {
    auto opened = co_await base::openService(executor_, "lock");
    if (!opened.ok()) {
      status_ = "Could not reach the Lock service: " + describe(opened.status());
    } else {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Lock::kInterfaceId);
      rpc::Lock::Client lock(transport);
      transport.start();
      auto status = SystemCallError::kSuccess;
      if (action == Action::kPassword) {
        status = (co_await lock.setPasswordRequest().send()).status();
      } else {
        auto request = lock.convertRequest();
        request.setConversion(action == Action::kEncrypt   ? ::VolumeConversion::ENCRYPT
                              : action == Action::kDecrypt ? ::VolumeConversion::DECRYPT
                                                           : ::VolumeConversion::REKEY);
        status = (co_await request.send()).status();
      }
      transport.stop();
      status_ = (status == SystemCallError::kSuccess)    ? ""
                : (status == SystemCallError::kCanceled) ? "Nothing was changed."
                : (status == SystemCallError::kBusy)
                    ? "The screen is asking something else; try again once it is answered."
                    : "The Lock service refused: " + describe(status);
    }
  }

  auto opened = co_await base::openService(executor_, "vfs");
  if (!opened.ok()) {
    status_ = "Could not reach the namespace: " + describe(opened.status());
    busy_ = false;
    co_return true;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client vfs(transport);
  transport.start();

  std::vector<Volume> volumes;
  auto mounts = co_await vfs.mountsRequest().send();
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      Volume volume{.target = mount.getTarget().cStr(),
                    .label = mount.getLabel().cStr(),
                    .user = mount.getUser(),
                    .locked = mount.getLocked()};
      auto request = vfs.encryptionRequest();
      request.setTarget(volume.target.c_str());
      auto answer = co_await request.send();
      if (!answer.ok() || (!volume.user && mount.getReadOnly())) {
        continue;
      }
      auto results = answer.results();
      volume.key = results.getKey();
      volume.converting = results.getConverting();
      volume.from = results.getFrom();
      volume.done = results.getDone();
      volume.total = results.getTotal();
      volume.stopped = results.getStopped().cStr();
      volumes.push_back(std::move(volume));
    }
  }
  transport.stop();

  volumes_ = std::move(volumes);
  loaded_ = true;
  busy_ = false;
  if (!following_ && !stopped_ &&
      std::ranges::any_of(volumes_, [](const Volume &volume) { return volume.converting; })) {
    executor_.spawn(follow());
  }
  co_return true;
}

base::Task EncryptionPage::follow() {
  following_ = true;
  if (!timed_) {
    timer_ = base::Timer::create();
    timed_ = true;
  }
  while (!stopped_ &&
         std::ranges::any_of(volumes_, [](const Volume &volume) { return volume.converting; })) {
    timer_.setAfter(std::chrono::seconds(2));
    if ((co_await base::Awaitable(executor_, timer_.handle()) != SystemCallError::kSuccess) ||
        stopped_) {
      break;
    }
    perform(Action::kNone);
  }
  following_ = false;
}
} // namespace desktop::settings
