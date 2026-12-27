@0x8a5139fd2f579c6f;

using Rpc = import "/base/rpc/desktop.capnp";

# The crash reporter: what the system does with an exception nothing else handled. It names where
# every thread of the process was, logs it, writes a minidump and a text report, and ends the
# process. See services/crashreporter.md.
interface CrashReporter {
  # What a crash was, without where its threads were.
  struct Summary {
    # Numbered from 1 as crashes arrive.
    identifier @0 :UInt64;

    program @1 :Text;
    path @2 :Text;
    processId @3 :UInt64;

    # The thread that raised the exception.
    threadId @4 :UInt64;

    # Seconds since 1970 UTC.
    time @5 :Int64;

    # What happened, as the log's first line about it says: "a page fault writing 0x0, where
    # nothing is mapped".
    description @6 :Text;

    # Where the text report and the minidump are, empty for one that was not written.
    text @7 :Text;
    dump @8 :Text;
  }

  struct Crash {
    summary @0 :Summary;
    threads @1 :List(Thread);
    modules @2 :List(Module);

    # Whether frames were left out to fit the reply in a message. The thread that raised the
    # exception keeps its first 64 and every other its first 16, as the log does, and threads past
    # what fits keep none. The text report has them all.
    shortened @3 :Bool;
  }

  struct Thread {
    id @0 :UInt64;
    name @1 :Text;

    # False for a thread that had not stopped when it was captured, which has no frames.
    stopped @2 :Bool;
    frames @3 :List(Frame);
  }

  # A frame of a thread's stack: its program counter, the first frame's, or a return address.
  # `module` is empty outside any object, and `function` where the object's symbols name none.
  struct Frame {
    pc @0 :UInt64;
    module @1 :Text;
    offset @2 :UInt64;
    function @3 :Text;
    functionOffset @4 :UInt64;
  }

  # An object the process had loaded, at the reservation the Loader labelled with its name.
  struct Module {
    name @0 :Text;
    path @1 :Text;
    start @2 :UInt64;
    size @3 :UInt64;
    base @4 :UInt64;
    buildId @5 :Data;
  }

  # The Loader's: a process it supervises raised an exception that its own handler and its debugger
  # passed on, and that its launcher gave no crash handler for (Loader.launch's `crashHandler`).
  # Answers once the service has taken the crash; what it does with it follows.
  #
  # `report` is the exception's ExceptionReport (<base/system/exception.h>). `exception` cannot be
  # resumed, and `process` can inspect the process and end it but not change it, as a crash handler
  # is given them; the process's other threads are already suspended. `program` is the program's
  # name, `path` where its image was loaded from, and `session` the Loader's session for it.
  # `service` says it provides a service, which other programs may be waiting on, so it is ended as
  # soon as it has been captured. `helper` says a running process of the same application launched
  # it, as a browser launches its renderers, and answers for its ending: it is ended as soon as it
  # has been captured too, and its crash is recorded but not shown on the desktop.
  #
  # kAccessDenied from any connection but the Loader's; kInvalid for a report of the wrong size.
  crashed @0 (exception :UInt32 $Rpc.handle(exception),
              process   :UInt32 $Rpc.handle(process),
              report    :Data,
              program   :Text,
              path      :Text,
              session   :UInt64,
              service   :Bool,
              helper    :Bool) -> ();

  # The crashes the service has recorded since it started, oldest first: the most recent, up to
  # kKeptCrashes in crashreporter.cpp. A crash is listed once its process has been ended and what it
  # captured has been named, logged and written.
  recent @1 () -> (crashes :List(Summary));

  # One crash `recent` lists, with its threads' frames and the objects loaded. kNotFound for one it
  # does not list.
  crash @2 (identifier :UInt64) -> (crash :Crash);

  # Whether the program `session`, as the Loader names it (Provider.connect), crashed and has not
  # ended. One held for a debugger is held no longer, and is answered once it has ended; one a
  # debugger has stays as it is. The Open service asks before it gives a running instance an opening
  # (services/open.md#single-instances).
  letGo @3 (session :UInt64) -> (crashed :Bool);

  # The compositor's: whether the desktop is drawn on the CPU because the GPU failed, which the bar
  # item shows as it does a crash until a person dismisses it or the GPU works again. kAccessDenied
  # without `crashreporter:gpu`.
  gpuFailed @4 (failed :Bool) -> ();
}
