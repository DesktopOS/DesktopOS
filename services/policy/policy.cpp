/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a person has approved applications to do
 *   Desktop Policy Service
 **********************************************************/
#include "../loader/manifest.h"
#include "approvals.h"
#include "grants.h"
#include "sheet.h"

#include <algorithm>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/server.h>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <memory>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <settings/state.h>
#include <string>
#include <unistd.h>
#include <vector>

// Keeps what a person approved each application to do and the files they chose for it, and asks
// them on the trusted path: the policy service of security.md. See services/policy.md.
namespace desktop::policy {
namespace {

// The scope of `policy` that lets a caller ask what an application may have, which only the Open
// service holds.
constexpr const char *kOpenScope = "open";

// Where the answers are kept, which no file view lets be written (kProtected in
// services/vfs/vfs.cpp).
constexpr const char *kProgram = "Policy";
constexpr const char *kApprovalsFile = "Approvals.json";
constexpr const char *kGrantsFile = "Grants.json";

int64_t now() { return static_cast<int64_t>(std::time(nullptr)); }

// A token no one can guess: 128 random bits in hexadecimal.
std::string newToken() {
  uint8_t bytes[16] = {};
  if (getentropy(bytes, sizeof(bytes)) != 0) {
    return {};
  }
  std::string token;
  for (auto byte : bytes) {
    constexpr const char *kDigits = "0123456789abcdef";
    token += kDigits[byte >> 4];
    token += kDigits[byte & 15];
  }
  return token;
}

// The bundle directory of an installed bundle's program, such as /User/Apps/Doom for
// /User/Apps/Doom/Doom, or empty for any other path.
std::string bundleOf(const std::string &program) {
  if (!filesystem::view::checkPath(program)) {
    return {};
  }
  auto bundle = program.substr(0, program.rfind('/'));
  auto parts = filesystem::view::components(program);
  if ((parts.size() < 2) ||
      !filesystem::sameName(parts[parts.size() - 1], parts[parts.size() - 2]) ||
      !loader::installedBundle(bundle)) {
    return {};
  }
  return bundle;
}

// Reads a file whole. False, with `missing` set, for one that is not there.
bool readFile(const std::string &path, std::string &text, bool &missing) {
  missing = false;
  auto *file = std::fopen(path.c_str(), "rb");
  if (!file) {
    missing = (errno == ENOENT);
    return false;
  }
  char buffer[4096];
  size_t read = 0;
  while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    text.append(buffer, read);
  }
  auto failed = std::ferror(file) != 0;
  std::fclose(file);
  return !failed;
}

// One review: an application, what it declares, and what its manifest says each is for.
struct Asked {
  std::string program;
  std::string name;
  std::vector<Item> items;
  std::vector<std::pair<std::string, std::string>> reasons;
};

// The reason a manifest gives for `item`, or nothing.
std::string reasonFor(const Asked &asked, const Item &item) {
  std::string key = (item.kind == Item::Kind::kJit) ? "jit" : item.name;
  for (const auto &[about, reason] : asked.reasons) {
    if (about == key) {
      return reason;
    }
  }
  return {};
}

// What a launch of the application may have, from the items approved.
void fill(::Approval::Builder approval, const std::vector<Item> &approved) {
  approval.setGiven(true);
  std::vector<const Item *> uses, folders;
  for (const auto &item : approved) {
    if (item.kind == Item::Kind::kUse) {
      uses.push_back(&item);
    } else if (item.kind == Item::Kind::kFolder) {
      folders.push_back(&item);
    } else if (item.kind == Item::Kind::kJit) {
      approval.setJit(true);
    }
  }
  auto useList = approval.initUses(static_cast<unsigned>(uses.size()));
  for (unsigned index = 0; index < useList.size(); ++index) {
    useList.set(index, uses[index]->name.c_str());
  }
  auto folderList = approval.initFiles(static_cast<unsigned>(folders.size()));
  for (unsigned index = 0; index < folderList.size(); ++index) {
    folderList[index].setPath(folders[index]->name.c_str());
    folderList[index].setWrite(folders[index]->write);
  }
}

// Keeps the answers and the files given to programs, and shows one sheet at a time, for every
// caller.
class Keeper {
public:
  explicit Keeper(base::Executor &executor) : executor_(executor), turn_(executor) {}

  // What `program` may have of what it declares, asking the person first if anything is
  // unanswered; kSuccess with `approved` set, or why not.
  base::Async<SystemCallError> review(std::string program, std::vector<Item> &approved) {
    Asked asked;
    if (auto status = read(program, asked); status != SystemCallError::kSuccess) {
      co_return status;
    }

    // One sheet at a time, since the compositor shows one trusted window; the answers are read
    // again once it is this review's turn, since the one before may have answered them.
    while (busy_) {
      co_await turn_;
    }
    busy_ = true;
    auto status = co_await ask(asked, approved);
    busy_ = false;
    turn_.notify();
    co_return status;
  }

  // Keeps `path` for `application`, setting `token` to what gives it again, or leaving it empty for
  // a program nothing is kept for.
  SystemCallError keepFile(const std::string &application, const std::string &path, bool write,
                           std::string &token) {
    if (!filesystem::view::checkPath(path)) {
      return SystemCallError::kInvalid;
    }
    if (!keptFor(application)) {
      return SystemCallError::kSuccess;
    }
    auto made = newToken();
    if (made.empty()) {
      return SystemCallError::kUnexpected;
    }
    token = grants().add(application, path, write, std::move(made), now()).token;
    keepGrants();
    return SystemCallError::kSuccess;
  }

  // The grant `token` names for `application`, marked as given now, or null.
  const Grant *redeemFile(const std::string &application, const std::string &token) {
    const auto *grant = keptFor(application) ? grants().use(application, token, now()) : nullptr;
    if (grant) {
      keepGrants();
    }
    return grant;
  }

  bool forgetFile(const std::string &application, const std::string &token) {
    if (!grants().forget(application, token)) {
      return false;
    }
    keepGrants();
    return true;
  }

private:
  // What the bundle `program` is in declares, and the reasons its manifest gives.
  SystemCallError read(const std::string &program, Asked &asked) {
    auto bundle = bundleOf(program);
    if (bundle.empty()) {
      base::logWarning("%s is not an installed application's program.", program.c_str());
      return SystemCallError::kInvalid;
    }
    asked.program = program;
    asked.name = bundle.substr(bundle.rfind('/') + 1);

    std::string text;
    auto missing = false;
    auto path = bundle + "/Manifest.json";
    if (!readFile(path, text, missing)) {
      if (!missing) {
        base::logWarning("%s could not be read.", path.c_str());
        return SystemCallError::kNotFound;
      }
      // Without a manifest it has whatever opened it has: everything.
      asked.items.push_back({Item::Kind::kEverything, {}, false});
      return SystemCallError::kSuccess;
    }

    loader::Declaration declaration;
    loader::Application application;
    std::string error;
    if (!loader::parseManifest(text, declaration, error) ||
        !loader::checkBundleDeclaration(declaration, asked.name, error)) {
      base::logWarning("%s is not a manifest the Loader would accept: %s.", path.c_str(),
                       error.c_str());
      return SystemCallError::kNotFound;
    }
    // Reasons only explain; a section the catalog would refuse just has none.
    if (loader::parseApplication(text, application, error)) {
      asked.reasons = std::move(application.reasons);
    }
    asked.items = itemsOf(declaration);
    return SystemCallError::kSuccess;
  }

  base::Async<SystemCallError> ask(const Asked &asked, std::vector<Item> &approved) {
    auto approvals = load();
    auto unanswered = approvals.unanswered(asked.program, asked.items);
    if (!unanswered.empty()) {
      std::vector<Question> questions;
      for (const auto &item : unanswered) {
        questions.push_back({item, reasonFor(asked, item)});
      }
      Sheet sheet(executor_, look_, asked.name, asked.program, std::move(questions),
                  approvals.find(asked.program) != nullptr);
      auto shown = false;
      auto answers = co_await sheet.run(shown);
      if (!answers) {
        co_return shown ? SystemCallError::kCanceled : SystemCallError::kNoCall;
      }

      // Read again, so nothing written while the sheet was shown is lost.
      approvals = load();
      std::vector<Item> yes, no;
      for (size_t index = 0; index < unanswered.size(); ++index) {
        ((*answers)[index] ? yes : no).push_back(unanswered[index]);
      }
      approvals.answer(asked.program, yes, no);
      settings::Diagnostic error;
      if (!settings::state::write(settings::state::file(kProgram, kApprovalsFile), approvals.save(),
                                  error)) {
        base::logWarning("What was approved for %s could not be kept: %s.", asked.program.c_str(),
                         error.format().c_str());
      }
    }

    approved = approvals.approved(asked.program, asked.items);
    // An application that declares nothing has everything, which the Loader gives it whatever it is
    // approved, so it is not opened unless that was.
    if ((asked.items.size() == 1) && (asked.items.front().kind == Item::Kind::kEverything) &&
        approved.empty()) {
      base::logInfo("%s was not allowed everything, so it is not opened.", asked.program.c_str());
      co_return SystemCallError::kAccessDenied;
    }
    co_return SystemCallError::kSuccess;
  }

  // The answers as they are kept now. Read for every review, so what another program with the whole
  // namespace wrote, such as the test suite, is followed.
  Approvals load() {
    Approvals approvals;
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(settings::state::file(kProgram, kApprovalsFile), value, missing,
                              error)) {
      if (!approvals.load(value)) {
        base::logWarning("What was approved for applications could not be read.");
      }
    } else if (!missing && !error.message.empty()) {
      base::logWarning("What was approved for applications could not be read: %s.",
                       error.format().c_str());
    }
    return approvals;
  }

  // The files given to programs, read the first time they are needed. This service alone writes
  // them, so they are not read again.
  Grants &grants() {
    if (!grantsRead_) {
      grantsRead_ = true;
      settings::Value value;
      settings::Diagnostic error;
      auto missing = false;
      if (settings::state::read(settings::state::file(kProgram, kGrantsFile), value, missing,
                                error) &&
          !grants_.load(value)) {
        base::logWarning("The files given to programs could not be read, so none are kept.");
      } else if (!missing && !error.message.empty()) {
        base::logWarning("The files given to programs could not be read: %s.",
                         error.format().c_str());
      }
    }
    return grants_;
  }

  // Keeps what grants() holds, which a later run of each program redeems.
  void keepGrants() {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kGrantsFile), grants_.save(),
                                error)) {
      base::logWarning("The files given to programs could not be kept: %s.",
                       error.format().c_str());
    }
  }

  base::Executor &executor_;
  Look look_;
  base::Waiters turn_;
  bool busy_ = false;
  Grants grants_;
  bool grantsRead_ = false;
};

// One caller's connection, which knows what it may ask from the scopes the Loader gave it.
class Connection final : public rpc::Policy::Service {
public:
  Connection(Keeper &keeper, std::string application, bool mayOpen)
      : keeper_(keeper), application_(std::move(application)), mayOpen_(mayOpen) {}

  base::rpc::Handled review(ReviewContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    std::vector<Item> approved;
    auto status = co_await keeper_.review(context.params().getProgram().cStr(), approved);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    fill(context.results().initApproval(), approved);
    context.reply();
    co_return;
  }

  base::rpc::Handled keepFile(KeepFileContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto params = context.params();
    std::string token;
    auto status = keeper_.keepFile(params.getApplication().cStr(), params.getPath().cStr(),
                                   params.getWrite(), token);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setToken(token.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled redeemFile(RedeemFileContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    const auto *grant = keeper_.redeemFile(context.params().getApplication().cStr(),
                                           context.params().getToken().cStr());
    if (!grant) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.results().setPath(grant->path.c_str());
    context.results().setWrite(grant->write);
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetFile(ForgetFileContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    if (!keeper_.forgetFile(context.params().getApplication().cStr(),
                            context.params().getToken().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  // Whether the caller was given policy:open, failing the call if not.
  template <typename Context> bool mayOpen(Context &context) {
    if (!mayOpen_) {
      base::logWarning("%s asked for what the Open service asks without policy:open.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
    }
    return mayOpen_;
  }

  Keeper &keeper_;
  const std::string application_;
  const bool mayOpen_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Keeper &keeper)
      : executor_(executor), keeper_(keeper) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    auto mayOpen = false;
    for (auto scope : context.params().getScopes()) {
      mayOpen = mayOpen || (std::string_view(scope.cStr()) == kOpenScope);
    }

    Caller caller;
    caller.connection =
        std::make_unique<Connection>(keeper_, context.params().getApplication().cStr(), mayOpen);
    caller.server = std::make_unique<rpc::Policy::Server>(
        executor_, context.paramHandles.client.take(), *caller.connection);
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<Connection> connection;
    std::unique_ptr<rpc::Policy::Server> server;
  };

  base::Executor &executor_;
  Keeper &keeper_;
  std::vector<Caller> callers_;
};
} // namespace
} // namespace desktop::policy

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    desktop::policy::Keeper keeper(executor);
    desktop::policy::ProviderImplementation provided(executor, keeper);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Policy service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
