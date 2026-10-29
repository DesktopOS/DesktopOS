/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intents
 *   Desktop Open Library
 **********************************************************/
#include <open/intent.h>

#include <base/log.h>
#include <base/process.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <exception>
#include <open.capnp.h>
#include <vector>

namespace desktop::open {

std::optional<Intent> takeIntent() {
  base::Channel channel(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(base::kIntentStartupHandle))));
  if (!channel.valid()) {
    return std::nullopt;
  }

  // One message, written before the program started, so it is there to read without waiting, and
  // no larger than a channel message may be.
  std::vector<capnp::word> words(65536 / sizeof(capnp::word));
  try {
    auto size = words.size() * sizeof(capnp::word);
    size_t handles = 0;
    if (!channel.tryRead(words.data(), &size, nullptr, &handles)) {
      return std::nullopt;
    }

    capnp::FlatArrayMessageReader reader(kj::arrayPtr(words.data(), size / sizeof(capnp::word)));
    auto given = reader.getRoot<::Intent>();
    Intent intent;
    intent.url = given.getUrl().cStr();
    intent.type = given.getType().cStr();
    for (auto file : given.getFiles()) {
      intent.files.push_back(
          {file.getPath().cStr(), file.getWrite(), file.getLine(), file.getColumn()});
    }
    return intent;
  } catch (const std::exception &thrown) {
    base::logWarning("The intent this program was opened with could not be read: %s.",
                     thrown.what());
    return std::nullopt;
  }
}

base::Channel sendIntent(const Intent &intent) {
  capnp::MallocMessageBuilder builder;
  auto made = builder.initRoot<::Intent>();
  made.setUrl(intent.url.c_str());
  made.setType(intent.type.c_str());
  auto files = made.initFiles(static_cast<unsigned>(intent.files.size()));
  for (unsigned index = 0; index < intent.files.size(); ++index) {
    files[index].setPath(intent.files[index].path.c_str());
    files[index].setWrite(intent.files[index].write);
    files[index].setLine(intent.files[index].line);
    files[index].setColumn(intent.files[index].column);
  }

  try {
    auto pair = base::Channel::create();
    auto flat = capnp::messageToFlatArray(builder);
    pair.first.write(flat.begin(), flat.size() * sizeof(capnp::word));
    return std::move(pair.second);
  } catch (const std::exception &thrown) {
    base::logWarning("An intent could not be written: %s.", thrown.what());
    return base::Channel();
  }
}
} // namespace desktop::open
