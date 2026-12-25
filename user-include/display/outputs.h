/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A display's outputs, served
 *   Desktop Display Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <display.capnp.h>
#include <display.rpc.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace desktop::display {

// The channels one output is served on: a server per Display.output call, each dropped once its
// caller has gone and it has finished answering. `forget` is told of each finished server before it
// is dropped, so the output can let go of the calls it left waiting, as Showing::forget does, or
// the server would never go idle.
class OutputChannels {
public:
  using Forget = std::function<void(const base::rpc::Server &)>;

  explicit OutputChannels(Forget forget) : forget_(std::move(forget)) {}

  // Serves `service` on `channel`, sweeping first, since a new caller is the next thing to happen.
  void serve(base::Executor &executor, base::Channel channel, rpc::Output::Service &service) {
    std::erase_if(servers_, [this](const auto &server) {
      if (!server->finished()) {
        return false;
      }
      if (forget_) {
        forget_(server->transport());
      }
      return server->idle();
    });
    auto server = std::make_unique<rpc::Output::Server>(executor, std::move(channel), service);
    server->start();
    servers_.push_back(std::move(server));
  }

private:
  Forget forget_;
  std::vector<std::unique_ptr<rpc::Output::Server>> servers_;
};

inline void setMode(::OutputMode::Builder mode, uint32_t width, uint32_t height,
                    uint32_t refreshMillihertz, bool subsampled = false,
                    uint32_t minimumRefreshMillihertz = 0, bool hdr = false) {
  mode.setWidth(width);
  mode.setHeight(height);
  mode.setRefreshMillihertz(refreshMillihertz);
  mode.setSubsampled(subsampled);
  mode.setMinimumRefreshMillihertz(minimumRefreshMillihertz);
  mode.setHdr(hdr);
}

// Display for an engine with one output, connected and lit at one mode for as long as the driver
// runs, as the firmware's framebuffer is. Display.output serves `output`, and Display.configure
// accepts only that output lit at that mode, without HDR or a transform, which Output.setColor sets
// on an engine that converts. Where the description offers variable refresh,
// configure turns it on and off through `variable`, and Display.outputs reports the change;
// otherwise the description never changes. Display.accelerator answers kNoCall unless a driver
// overrides it.
class SingleOutput : public rpc::Display::Service {
public:
  struct Description {
    std::string connector;
    bool builtIn = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t refreshMillihertz = 0;
    std::vector<uint8_t> edid;
    // The slowest refresh the mode offers with variable refresh, or zero for none, and what turns
    // it on (true) or off, answering whether it did.
    uint32_t minimumRefreshMillihertz = 0;
    std::function<base::Async<bool>(bool variable)> variable;
    // Whether the output's engine converts what it shows (OutputInfo.colorTransform), so its
    // Output.setColor takes a transform.
    bool colorTransform = false;
  };

  SingleOutput(base::Executor &executor, rpc::Output::Service &output, Description description,
               OutputChannels::Forget forget)
      : executor_(executor), output_(output), description_(std::move(description)),
        channels_(std::move(forget)) {}

  // A caller already told of the output waits until variable refresh is turned on or off.
  base::rpc::Handled outputs(OutputsContext context) override {
    if (context.params().getSince() == generation_) {
      waiting_.push_back(std::move(context));
      co_return;
    }
    describe(context);
    co_return;
  }

  base::rpc::Handled output(OutputContext context) override {
    if (context.params().getIdentifier() != 0) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto pair = base::Channel::create();
    channels_.serve(executor_, std::move(pair.first), output_);
    context.handles.output = std::move(pair.second);
    context.reply();
    co_return;
  }

  base::rpc::Handled configure(ConfigureContext context) override {
    auto settings = context.params().getOutputs();
    if (settings.size() > 1) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::optional<bool> variable;
    for (auto setting : settings) {
      if (setting.getIdentifier() != 0) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      if (!setting.getLit()) {
        context.fail(SystemCallError::kNoCall);
        co_return;
      }
      auto mode = setting.getMode();
      auto refresh = mode.getRefreshMillihertz();
      auto minimum = mode.getMinimumRefreshMillihertz();
      if ((mode.getWidth() != description_.width) || (mode.getHeight() != description_.height) ||
          (refresh && (refresh != description_.refreshMillihertz)) ||
          (minimum && (minimum != description_.minimumRefreshMillihertz)) || mode.getHdr() ||
          setting.hasTransform()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      variable = minimum != 0;
    }
    if (variable && (*variable != variable_)) {
      if (!description_.variable || !co_await description_.variable(*variable)) {
        context.fail(SystemCallError::kNoCall);
        co_return;
      }
      variable_ = *variable;
      ++generation_;
      for (auto &waiting : waiting_) {
        describe(waiting);
      }
      waiting_.clear();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled accelerator(AcceleratorContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  // `caller`'s Display channel has ended: drops the Display.outputs calls it left waiting, so its
  // server can go idle and be reaped.
  void forget(const base::rpc::Server &caller) {
    std::erase_if(waiting_, [&caller](const OutputsContext &context) {
      return context.replyTarget().server == &caller;
    });
  }

protected:
  base::Executor &executor_;

private:
  // Answers an outputs call with the one output as it is now.
  template <typename Context> void describe(Context &context) {
    context.results().setGeneration(generation_);
    auto described = context.results().initOutputs(1)[0];
    described.setIdentifier(0);
    described.setConnector(description_.connector.c_str());
    described.setBuiltIn(description_.builtIn);
    described.setConnected(true);
    described.setColorTransform(description_.colorTransform);
    if (!description_.edid.empty()) {
      described.setEdid(capnp::Data::Reader(description_.edid.data(), description_.edid.size()));
    }
    setMode(described.initModes(1)[0], description_.width, description_.height,
            description_.refreshMillihertz, false, description_.minimumRefreshMillihertz);
    described.setLit(true);
    setMode(described.initMode(), description_.width, description_.height,
            description_.refreshMillihertz, false,
            variable_ ? description_.minimumRefreshMillihertz : 0);
    context.reply();
  }

  rpc::Output::Service &output_;
  Description description_;
  uint32_t generation_ = 1;
  bool variable_ = false;
  OutputChannels channels_;
  std::vector<OutputsContext> waiting_;
};
} // namespace desktop::display
