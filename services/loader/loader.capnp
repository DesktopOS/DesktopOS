@0xcb910a29e26ec349;

using Rpc = import "/base/rpc/desktop.capnp";

# What the Loader will do for a program that holds a channel to it.
#
# A process is created holding one channel end, and this is what is spoken over it. So the answer to
# "what may this program do" is "whatever this interface offers", and a program that was given no
# channel can do none of it.
interface Loader {
  # Launches an app and returns its process handle. Bare names resolve under /Desktop/Apps;
  # absolute paths use VFS. Bootstrap launches use the archive until the catalog is active. A file
  # starting with #! is started by the interpreter it names (library/loader.md#interpreter-lines).
  # Returns kNotFound for a name that is absent and for an image that cannot be started alike, and
  # kBusy for a program or library something has open for writing (library/loader.md#code-files), and
  # kUnexpected for one that cannot be read (library/loader.md#files-that-cannot-be-read).
  # The returned handle permits observation and control; duplicate with fewer rights to delegate.
  # Optional Stream channels supply stdin/stdout/stderr. A program given none has no terminal: its
  # output goes to the log and its input is unavailable. A Stream is never a terminal. See
  # services/output.md.
  # Channels are transferred, so duplicate first if the caller needs to retain a handle.
  #
  # A stream may instead be a ring in shared pages, one end of a pipe or of a pseudoterminal: its
  # `...Ring` pages and `...RingEvent` end (see user-include/base/pipe.h and
  # user-include/base/pseudoterminal.h), both or neither, in place of the channel. The program then
  # reads or writes the ring itself, and nothing serves it. A pseudoterminal's slave end is the
  # program's terminal. A ring given with a channel for the same stream is closed unused. See
  # services/files.md#pipes and services/terminal.md#pseudoterminals.
  #
  # `terminal` asks for a program that is given no streams and declares no use of `windows`, or only
  # `windows:automate`, to run in a new Terminal window, as a person launching a command-line program
  # expects. The process is then that Terminal's, which ends with the program's status once its
  # window is closed.
  #
  # The process handle can wait for the process, read its exit code, post to its attention object
  # (kernel/attention.md), suspend it (processSuspend, as a shell stops a job) and end it. With `debug` it has every right instead, so the caller can
  # inspect and control the process, and `suspension` keeps the process's threads from running
  # until the caller closes it, so a debugger can attach before the first instruction. See
  # kernel/exceptions.md.
  #
  # `crashHandler` receives the program's unhandled exceptions instead of the crash reporter
  # (services/crashreporter.md), as setCrashHandler describes.
  #
  # `handles` are given to the program as they are, each under the identifier at the same index of
  # `handleIds`, which it takes with takeStartupHandle (user-include/base/process.h). At most
  # kMaxStartupHandles, every one present, and each identifier once; kInvalid otherwise. A program
  # given handles is never started in a Terminal. See library/loader.md#handles-at-launch.
  #
  # Every launch is bounded by the caller's authority: the program has what both its manifest and
  # the caller allow, and one without a manifest has the caller's. `restriction`, when set, is what
  # the program may do instead, and must ask for nothing beyond both, or the launch fails with
  # kAccessDenied. kInvalid for `terminal` with a restriction, or from a restricted program. See
  # library/loader.md#bounded-launches and #restricted-launch.
  #
  # `profile` bounds the launch by the authority the caller was started with rather than its own,
  # with or without a restriction, as a terminal runs its shell under a sandbox profile, if the
  # caller was given `loader:profile`; otherwise it bounds nothing more than any launch. See
  # library/loader.md#profile-launches.
  #
  # `open` starts the program as itself, as the Open service opens programs, if the caller was given
  # `loader:open`: bounded only by its declaration, as the Loader's own starts are, with the file
  # view an opened program has, which `grants` add to, and with the initial program's environment
  # (system.boot's initialEnvironment) in place of `environment`. Each grant must be within what the
  # session `grantor` sees, since it passes on files that program chose to give. kAccessDenied for `open`
  # from a caller without the scope or for a grant beyond the grantor's view; kInvalid for a
  # malformed grant, or for `open` with a restriction or `profile`. See
  # library/loader.md#opened-programs.
  #
  # A restricted launch with a view may name a `grantor` too, from a caller given `loader:open`: the
  # program whose files the launched one reads for the caller, as the Open service's sniffer does.
  # The view must then be within what `grantor` sees, or the launch fails with kAccessDenied; a
  # grantor without a restricted view is kInvalid. See services/open.md#the-sniffer.
  #
  # `asker`, when not zero, is the program that asked the caller for the launch, which `grantor`
  # must be or must have launched, or the launch fails with kAccessDenied: a Terminal passes on the
  # files its shell sees, which the Terminal itself may not. See services/open.md#plumbing.
  #
  # `approval`, when given with `open`, is what a person approved of the program's declaration on
  # its review sheet: of the `uses` entries a sheet asks about and the folders of its declaration,
  # the program has only those it names, as the Open service opens an installed bundle. kInvalid
  # without `open`. See security.md#the-review-sheet.
  #
  # `kept`, when given with `open`, are the folders a person chose for the application in a Choose
  # Folder dialog, which it sees whenever it is opened, as `grants` add to its view but with no
  # grantor to be within, since no program passes them on. kInvalid without `open` or for a
  # malformed grant. See services/open.md#chosen-folders.
  #
  # `related`, when given with `open`, are files beside `grants` that the program declares it reads
  # with them, such as a film's subtitles, added to read only where `grantor` sees them wholly and
  # left out otherwise, rather than refusing the launch. kInvalid without `open` or for a malformed
  # grant. See services/open.md#related-files.
  #
  # `background` is for a program the system runs with no window and no Terminal, which nothing
  # else would ask to end: endPrograms asks it to terminate (kSignalTerminate) before it waits.
  # kNotReady once the machine has begun to stop, so that whatever keeps such a program running
  # does not start it again then. kInvalid with `terminal`. See library/loader.md#background-programs.
  #
  # `linux`, when not empty, has the program act for a Linux guest, if the caller was given
  # `loader:linux`: its services know it by this name, applications::kLinux, an isolated guest's
  # (applications::isLinux) or an installed bundle's program, as a Linux tool's is, an application
  # of its own, rather than by its own, as the worker that shows the windows of Linux's programs is.
  # kAccessDenied without the scope; kInvalid for another name. See library/loader.md#linux.
  #
  # `remote`, when not zero, has the program belong to a remote session, a number its server chose for
  # it, if the caller was given `loader:remote`, as the SSH server is, or `loader:open`, as the Open
  # service passes on its caller's. Whatever the program launches belongs to it too. Its services are
  # told so (Provider.connect), and it has no cameras or microphones, whatever it declares.
  # kAccessDenied without either scope. See library/loader.md#remote-sessions.
  #
  # `priority` starts the program below normal, as a Unix child inherits its parent's niceness: the
  # Loader sets the level before the program's first thread runs, and lowers a manifest's level to
  # it. The C library asks for its own process's level when that is below normal. Starting a
  # program at normal needs no right, so this asks for nothing a caller could not have. See
  # kernel/scheduling.md#from-user-space.
  #
  # `session` identifies the program to its services (Provider.connect) and to `widen`.
  launch @0 (name          :Text,
             standardOut   :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream"),
             standardError :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream"),
             standardIn    :UInt32 $Rpc.handle(channel) $Rpc.speaks("Stream"),
             arguments     :List(Text),
             environment   :List(Text),
             terminal      :Bool,
             crashHandler  :UInt32 $Rpc.handle(channel),
             debug         :Bool,
             standardInRing         :UInt32 $Rpc.handle(pageset),
             standardInRingEvent    :UInt32 $Rpc.handle(event),
             standardOutRing        :UInt32 $Rpc.handle(pageset),
             standardOutRingEvent   :UInt32 $Rpc.handle(event),
             standardErrorRing      :UInt32 $Rpc.handle(pageset),
             standardErrorRingEvent :UInt32 $Rpc.handle(event),
             handles   :List(UInt32) $Rpc.handle(any),
             handleIds :List(UInt32),
             restriction :Restriction,
             profile     :Bool,
             open        :Bool,
             grants      :List(FileGrant),
             grantor     :UInt64,
             priority    :LaunchPriority,
             approval    :Approval,
             asker       :UInt64,
             kept        :List(FileGrant),
             related     :List(FileGrant),
             background  :Bool,
             linux       :Text,
             remote      :UInt64)
         -> (process    :UInt32 $Rpc.handle(process),
             suspension :UInt32 $Rpc.handle(suspend),
             session    :UInt64);

  # Loads a shared object into the calling process.
  #
  # The target is the process this channel was opened from; a Loader connection is per-process, so
  # there is no way to name another. `name` is a soname, looked up where the caller's own libraries
  # came from.
  #
  # `objects` lists what was newly placed, dependencies first, so running their initializers in
  # order initializes each dependency before its dependents. It is empty for a name already loaded,
  # which is not an error: the reference count increases and `base` refers to the existing object.
  #
  # `base` is the named object's address, which closeObject takes. It is never zero; failures are
  # errors. kNotFound: no library directory has the name. kBadFormat: the image cannot be placed.
  # kNoCall: a relocation requires a static TLS offset for an object loaded after startup.
  openObject @1 (name :Text, global :Bool) -> (base :UInt64, objects :List(Object));

  # Ends every program in a scope and reports what is left.
  #
  # Only the Loader holds process handles, so this and `signal` are the only ways to end a program
  # that will not exit. This one cannot target one program: it exists for shutdown, and `signal`
  # ends a chosen one under rules of its own.
  #
  # Each session in scope except `initiator` is given up to `graceMilliseconds` to exit, on the
  # assumption that it has already been asked to (for example, by the compositor's advisory close
  # for windowed programs). One launched with `background` is asked here. The initiator is a Power caller that declared `readyToStop`; its
  # stop request waits for failure and it cannot finish that call on success. Anything left is
  # terminated, followed by a short settle so the memory is released before the reply. `keep`
  # lists programs, by manifest program name, that are left alone. The caller is never ended by its
  # own request. Only the Loader's declared Power service may set `initiator`.
  #
  # `ended` counts programs that exited on their own, `terminated` those that were killed, and
  # `remaining` those still running afterward. A nonzero `remaining` does not fail this RPC; Power
  # logs it and continues. See services/power.md for the shutdown limitation.
  #
  # kAccessDenied if the caller is not the program declaring the `power` service. The Loader identifies
  # the caller by the session it created; nothing in the message identifies it.
  endPrograms @3 (scope :ProgramScope, graceMilliseconds :UInt32, keep :List(Text),
                  initiator :UInt64)
      -> (ended :UInt32, terminated :UInt32, remaining :UInt32);

  # Sends the calling process's unhandled exceptions to `handler` rather than the crash reporter
  # (services/crashreporter.md). The Loader supervises every process it starts (see
  # kernel/exceptions.md), and is offered each exception the process's own handler and its debugger
  # passed on, with the process's other threads suspended.
  #
  # Each arrives on `handler` as a message in the exception channel format, an ExceptionReport with
  # the exception's handle, followed by a second handle: the process, which can inspect and end it.
  # The exception cannot be resumed. Deciding it or closing it ends the process; a handler that does
  # neither within 30 seconds has the process ended for it. A launcher sets this for its child with
  # launch's `crashHandler`.
  setCrashHandler @4 (handler :UInt32 $Rpc.handle(channel)) -> ();

  # Adds `grants` to the file view of the running program `session`, of the running programs it
  # launched that see what it sees, having been given no view of their own, and of what any of them
  # launches from then on, each replacing whatever it had at that path, as the Open service does
  # once a person has chosen a file for it. Their connections to the namespace see them at once. A
  # program that sees the whole namespace is left as it is. `chosen` says a person chose them in a
  # file dialog just now, so that those given to write may be written even where they are startup
  # files the namespace protects (services/files.md#file-views); a saved grant given again is not
  # chosen. `grantor`, when not zero, is the running program whose files they are, as a drag's
  # source is the program whose files are dropped: each must be wholly within what it sees, and is
  # given only as it sees it, read only where it may only read. `asker`, when not zero, is the
  # program that asked the caller, which `grantor` must be or must have launched, as for `launch`:
  # a Terminal passes on the files its shell sees. With `optional`, one the grantor does not wholly
  # see is left out rather than refusing the call, as related files are. Answers with the
  # program's `application`, as the Loader names it to its services (Provider.connect), which the
  # Open service keeps recent documents under, or empty for a program nothing is kept for
  # (Provider.connect's `kept`), and the grants `given` as they were added, which with a grantor
  # may be narrower than asked.
  #
  # kAccessDenied unless the caller was given `loader:open`, for a file the grantor does not see,
  # or for a grantor that is not the asker or launched by it; kNotFound for a session that has
  # ended and kInvalid for a malformed grant. See library/loader.md#opened-programs.
  widen @5 (session :UInt64, grants :List(FileGrant), chosen :Bool, grantor :UInt64,
            optional :Bool, asker :UInt64)
      -> (application :Text, given :List(FileGrant));

  # Gives the running program `session`, which the caller launched, the files and folders at
  # `paths`, each as the caller sees it, read only where the caller may only read, as a Terminal
  # gives its shell what was dropped on its window. Programs `session` launched that see what it
  # sees have them too, and so does whatever any of them launches from then on, as widen gives
  # them. A program that sees the whole namespace is left as it is.
  #
  # kAccessDenied for a program the caller did not launch or a path it does not wholly see;
  # kNotFound for a session that has ended; kInvalid for a path that is not absolute, holds `.` or
  # `..` or is named twice, or more than 64 paths (loader::kMaximumShared). See
  # library/loader.md#sharing-files.
  share @6 (session :UInt64, paths :List(Text)) -> ();

  # Whether the running program `session` sees the whole of each of `grants`, and may change those
  # marked `write`: what it may offer another program as its own files, as the Open service asks
  # for the compositor before a window offers files cut, copied or dragged
  # (services/windows.md#files-cut-and-copied). A program that sees the whole namespace sees them
  # all. A path in /tmp is refused for a program with a private /tmp, which is not the /tmp the
  # program pasting it would see.
  #
  # kAccessDenied unless the caller was given `loader:open`, and for a grant the program does not
  # wholly see or may not change as asked; kNotFound for a session that has ended; kInvalid for a
  # malformed grant.
  sees @8 (session :UInt64, grants :List(FileGrant)) -> ();

  # Asks the running program whose process has the identity `process`, as Stats lists it and
  # objectInfo reports it, for attention, or ends it: what `kill` does with a process ID naming
  # neither its caller nor a child it started, and what Activity's End and Force End do.
  #
  # `events` are posted to the process's attention object as attentionPost posts them
  # (kernel/attention.md), so a request to terminate ends a program that does not catch it. `end`
  # terminates it instead, whatever `events` holds, with the exit code SIGKILL gives
  # (signalledExitCode in process.h). With neither, it asks only whether the caller may.
  #
  # Any program the Loader started may be named, services and drivers among them, except an
  # essential one, whose end would restart the machine. The kernel and the Loader are not programs
  # it started. See library/loader.md#ending-a-chosen-program.
  #
  # kAccessDenied unless the caller was given `loader:signal`, which full access carries, and for an
  # essential program; kNotFound for an identity naming no running program the Loader started;
  # kInvalid for events outside kSignalAttention.
  signal @7 (process :UInt64, events :UInt32, end :Bool) -> ();

  # Has the running program `session`, and whatever it launches from then on and those launch, act on
  # behalf of the Linux guest `linux` names, as `launch` names one: they keep their own names, and
  # their services are told the guest's beside them (Provider.connect's `guest`). For the `linux` that
  # runs the host's commands for a guest (services/vms.md#desktop-commands-in-linux). An opened
  # program acts on nobody's behalf, whoever asked for it.
  #
  # kAccessDenied unless the caller was given `loader:linux`; kInvalid for another name; kNotFound for
  # a session that has ended. See library/loader.md#linux.
  actFor @9 (session :UInt64, linux :Text) -> ();

  # Releases one reference taken by openObject. kNotFound if nothing was opened at `base`.
  #
  # The object stays mapped; nothing is unloaded while the process lives. See library/loader.md for
  # what unloading would require.
  closeObject @2 (base :UInt64) -> ();
}

# What a restricted launch lets a program do, which is never more than its manifest declares or its
# launcher has. See library/loader.md#restricted-launch.
struct Restriction {
  # Entries as a manifest's `uses` writes them, with the baseline services it keeps named: a
  # restricted program opens no service it is not given here.
  uses @0 :List(Text);

  # Whether it may make executable memory, which its manifest's `jit` must also allow.
  jit @1 :Bool;

  # Whether `files` is the program's file view, rather than its launcher's: the subtrees of the
  # namespace it sees, at their real paths, which must be within what its launcher sees. A path in
  # none of them is missing. See services/files.md#file-views.
  view @2 :Bool;
  files @3 :List(FileGrant);

  # When not empty, the program and what it launches see a private /tmp of this name at /tmp,
  # writable, inside whichever /tmp the launcher sees: one component of up to 64 bytes. Programs
  # given the same name by launchers seeing the same /tmp share it. See
  # services/files.md#private-tmp.
  temporary @4 :Text;

  # Entries written as `uses` are, which the program has if its manifest and its launcher both
  # allow them and goes without otherwise, rather than the launch failing: for a launcher that may
  # have been given less than its own manifest declares, as when a person declined part of it on
  # its review sheet. See library/loader.md#restricted-launch.
  optional @5 :List(Text);

  # The most memory, in bytes, the program may own, counted as the kernel counts a process's pages
  # for its page limit (ProcessLimit::kPages), or zero to ask for no ceiling of its own. The
  # launcher's ceiling bounds it, so the lower of the two applies, and it bounds whatever the
  # program launches in turn. A program reaching it is ended at its next page fault. See
  # library/loader.md#restricted-launch.
  memory @6 :UInt64;

  # Whether all of this only bounds the program, as a sandbox profile does: it then has what of
  # `uses`, `optional`, `jit` and `files` its manifest and its launcher both allow, rather than the
  # launch failing for what they do not. See library/loader.md#restricted-launch.
  bounds @7 :Bool;
}

# What a person approved of an application's declaration, which narrows it when it is opened. See
# Loader.launch.
struct Approval {
  # Whether the launch carries one; without, the declaration is whole.
  given @0 :Bool;

  # The `uses` entries approved of those a person is asked about, as the manifest writes them.
  uses @1 :List(Text);

  # The folders of its `files` approved, each to write or only to read.
  files @2 :List(FileGrant);
}

# One subtree of a file view: an absolute path, without `.` or `..`, and whether what is below it
# may be changed. The deepest grant holding a path decides.
struct FileGrant {
  path @0 :Text;
  write @1 :Bool;
}

# The levels a launch may ask to start a program at, ProcessPriority's at or below normal.
enum LaunchPriority {
  normal @0;
  low @1;
  idle @2;
}

# Which programs a stop applies to.
#
# A session that provides a service is a service; everything else is an app, the same distinction
# the Loader uses to decide what can be opened by name.
enum ProgramScope {
  apps @0;
  services @1;
}

# One object the Loader placed in a running process, as that process needs to see it.
#
# Object locations, initializers and TLS templates for the process runtime.
struct Object {
  # The object's requested name (a soname or path).
  name @0 :Text;

  # Where it was placed and where its program headers are. Both are addresses in the calling
  # process.
  base @1 :UInt64;
  phdrs @2 :UInt64;
  phdrCount @3 :UInt64;

  # Initializers to run before anything in the object is called. The Loader cannot call into the
  # process, so the caller runs them in the order they arrive.
  initArray @4 :UInt64;
  initCount @5 :UInt64;

  # TLS templates and module index. Blocks are allocated lazily inside the calling process.
  tlsImage @6 :UInt64;
  tlsImageSize @7 :UInt64;
  tlsSize @8 :UInt64;
  tlsAlign @9 :UInt64;
  tlsIndex @10 :UInt64;
  tlsBias @11 :UInt64;
}
