/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Media key routing tests
 *   Desktop Core Program
 **********************************************************/
#include "media-players.h"

#include <stdio.h>

namespace {

using desktop::compositor::MediaPlayers;
using Playback = MediaPlayers::Playback;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// Three players, named by their addresses, of the programs 1, 2 and 3.
const int kMusic = 0, kFilm = 0, kPage = 0;
constexpr uint64_t kMusicProgram = 1, kFilmProgram = 2, kPageProgram = 3, kEditor = 9;

void testLatest() {
  MediaPlayers players;
  check(!players.chosen(0), "a key with nothing to play");
  check(!players.chosen(kEditor), "a key with nothing to play and a program focused");

  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  check(players.chosen(kEditor) == &kMusic, "the only player gets keys without the focus");
  players.report(&kFilm, kFilmProgram, Playback::kPlaying);
  check(players.chosen(kEditor) == &kFilm, "the latest to start gets them");
  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  check(players.chosen(kEditor) == &kFilm, "saying again that it plays is not starting");

  players.report(&kFilm, kFilmProgram, Playback::kPaused);
  check(players.chosen(0) == &kFilm, "pausing keeps the keys, so the next press resumes it");
  players.report(&kMusic, kMusicProgram, Playback::kPaused);
  check(players.chosen(0) == &kFilm, "another pausing does not take them");
  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  check(players.chosen(0) == &kMusic, "another starting again does");
}

void testFocused() {
  MediaPlayers players;
  players.report(&kFilm, kFilmProgram, Playback::kPaused);
  check(!players.chosen(kEditor), "a player that has played nothing gets no keys without focus");
  check(players.chosen(kFilmProgram) == &kFilm, "and gets them with it");

  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  check(players.chosen(kFilmProgram) == &kFilm, "a focused player comes before one playing");
  check(players.chosen(kEditor) == &kMusic, "which has them once the focus goes elsewhere");

  players.report(&kFilm, kFilmProgram, Playback::kNone);
  check(players.chosen(kFilmProgram) == &kMusic,
        "a focused program with nothing to play leaves them to the latest");

  // One program with two players, as a browser showing two previews is.
  players.report(&kFilm, kFilmProgram, Playback::kPlaying);
  players.report(&kPage, kFilmProgram, Playback::kPlaying);
  players.report(&kMusic, kMusicProgram, Playback::kPaused);
  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  check(players.chosen(kFilmProgram) == &kPage, "the focused program's latest of two");
}

void testPlaying() {
  MediaPlayers players;
  check(players.playing().empty(), "nothing plays at first");
  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  players.report(&kFilm, kFilmProgram, Playback::kPaused);
  players.report(&kPage, kPageProgram, Playback::kPlaying);
  check(players.playing() == std::vector<MediaPlayers::Player>{&kMusic, &kPage},
        "those playing, and not one paused");
  players.report(&kMusic, kMusicProgram, Playback::kPaused);
  players.gone(&kPage);
  check(players.playing().empty(), "none once they pause and go");
}

void testGone() {
  MediaPlayers players;
  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  players.report(&kPage, kPageProgram, Playback::kPlaying);
  players.gone(&kPage);
  check(players.chosen(0) == &kMusic, "a player that has gone leaves the keys to the one before");
  players.gone(&kMusic);
  check(!players.chosen(kMusicProgram), "and the last leaves them to none");

  // One with nothing to play has forgotten when it started.
  players.report(&kMusic, kMusicProgram, Playback::kPlaying);
  players.report(&kMusic, kMusicProgram, Playback::kNone);
  players.report(&kMusic, kMusicProgram, Playback::kPaused);
  check(!players.chosen(0), "a player with something new to play has not started it");
}
} // namespace

int main() {
  testLatest();
  testFocused();
  testPlaying();
  testGone();
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  return 0;
}
