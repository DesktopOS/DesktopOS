/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How sound plays, from a command line
 **********************************************************/
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstdio>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <string_view>

// Shows how long sound takes to be heard and how often it was cut short. See
// services/audio.md#interruptions.
namespace {
int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: sound\n");
  fprintf(out,
          "  Shows what sound plays through, how long it takes to be heard, and how often it\n");
  fprintf(out, "  was cut short since the computer started:\n");
  fprintf(out, "  late     the sound device ran out before more was mixed\n");
  fprintf(out, "  ran out  a program was late with its sound\n");
  return status;
}
} // namespace

int main(int argc, char *argv[]) {
  using namespace desktop;
  if (argc > 1) {
    std::string_view option = argv[1];
    return usage((argc == 2) && ((option == "--help") || (option == "-h")) ? 0 : 1);
  }
  auto opened = base::openService("audio");
  if (!opened.ok()) {
    fprintf(stderr, "sound: could not reach the audio service.\n");
    return 1;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  auto answered = audio.stateRequest().send().wait();
  if (!answered.ok()) {
    fprintf(stderr, "sound: the audio service did not answer.\n");
    return 1;
  }
  auto state = answered.results();
  if (state.getOutput().size()) {
    printf("output   %s, %u Hz\n", state.getOutput().cStr(), state.getSampleRate());
    printf("latency  %.1f ms, mixed %.1f ms at a time\n", state.getLatency() / 1e3,
           state.getPeriodFrames() * 1e3 / state.getSampleRate());
    printf("streams  %u\n", state.getStreams());
  } else {
    printf("Nothing is playing.\n");
  }
  printf("late     %llu (%.1f ms of silence)\n", static_cast<unsigned long long>(state.getLate()),
         static_cast<double>(state.getSilence()) / 1e3);
  printf("ran out  %llu\n", static_cast<unsigned long long>(state.getRanOut()));
  return 0;
}
