@0xb5d1f0a63c0e4a27;

# What a window or a bar item says about itself, which the desktop shows as a quiet mark: one state
# at a time, the newest replacing the last. Window.setStatus and BarItem.state carry it. See
# services/status.md.

# What a program is doing, from needs nothing to needs a person now. The order is the order of
# urgency, by which the mark of a place several windows share is chosen.
enum StatusState {
  # Nothing to say.
  none @0;

  # Busy, and needing nothing from a person.
  working @1;

  # There is something a person has not seen: a finished build, a message. Gone once they look.
  new @2;

  # It stopped with a problem. Gone once they look.
  failed @3;

  # It cannot go on without a person. Gone once the program says it has its answer.
  waiting @4;

  # Useless if dealt with later: a call, an alarm, a battery about to run out. The only state that
  # interrupts, with a toast, and only for a program that may.
  critical @5;
}

# What a time-critical status is about, which is all a locked display shows of it.
enum StatusKind {
  other @0;
  call @1;
  alarm @2;
}

# A button of a time-critical status's toast. `id` names it to the program that gave it: lower-case
# letters, digits and hyphens, at most window::kMaximumCommandId bytes. The title is at most
# window::kMaximumStatusTitle bytes.
struct StatusAction {
  id @0 :Text;
  title @1 :Text;
}

struct StatusRecord {
  state @0 :StatusState;

  # Everything outstanding rather than the last event, in one line of at most
  # window::kMaximumStatusLine bytes of UTF-8 without control characters: the question, the reason,
  # the result, or what it is doing. It may be empty.
  line @1 :Text;

  # How far along a working status is, from 0 to 1, or negative where that is not known.
  progress @2 :Float32 = -1;

  # For a time-critical status, and ignored for any other: what it is about, and at most
  # window::kMaximumStatusActions buttons.
  kind @3 :StatusKind;
  actions @4 :List(StatusAction);
}
