@0xcb910a29e26ec349;

using Rpc = import "/base/rpc/desktop.capnp";

# What the Loader will do for a program that holds a channel to it.
#
# A process is created holding one channel end, and this is what is spoken over it. So the answer to
# "what may this program do" is "whatever this interface offers", and a program that was given no
# channel can do none of it.
interface Loader {
  # Launches an app and returns its process handle. Bare names resolve under /Desktop/Apps;
  # absolute paths use VFS. Bootstrap launches use the archive until the catalog is active.
  # Returns kNotFound for absent apps and kBadFormat for unsupported images.
  # The returned handle permits observation and control; duplicate with fewer rights to delegate.
  # Optional Stream channels supply stdin/stdout/stderr; absent streams use the default console.
  # Channels are transferred, so duplicate first if the caller needs to retain a handle.
  launch @0 (name          :Text,
             standardOut   :UInt32 $Rpc.handle(channel),
             standardError :UInt32 $Rpc.handle(channel),
             standardIn    :UInt32 $Rpc.handle(channel),
             arguments     :List(Text),
             environment   :List(Text))
         -> (process :UInt32 $Rpc.handle(process));

  # Loads a shared object into the calling process and returns what it took to do so.
  #
  # The caller is the process this channel was opened from -- a Loader connection is per-process, so
  # there is no way to ask for an object to be placed anywhere else. `name` is a soname, looked up
  # in the same place the caller's own libraries came from.
  #
  # `objects` is what was newly placed, dependencies first, so that running their initialisers in
  # order runs a dependency before whatever needed it. It is empty for a name already loaded, which
  # is not an error: the reference count moves and `base` names what was already there.
  #
  # `base` is where the named object was placed, and is what closeObject takes back. Zero is never a
  # valid answer; a failure is reported as an error instead. kNotFound is a name no library
  # directory holds, kBadFormat an image this cannot place, and kNoCall an object needing something
  # this cannot give it after start-up -- thread-local storage of its own.
  openObject @1 (name :Text, global :Bool) -> (base :UInt64, objects :List(Object));

  # Ends every program of one kind, and says what is left.
  #
  # Only the Loader holds a process handle, so this is the only place a program that will not go can
  # be made to. Deliberately not a way to end one program: what asks for this is a machine stopping,
  # and naming a victim is a different facility with different rules.
  #
  # Every session in scope is waited for, up to `graceMilliseconds`, in the expectation that
  # something has already asked it to stop -- the compositor's advisory close, for a program with a
  # window. What has not gone by then is terminated, and a short settle follows so that the memory
  # is actually back before the reply. `keep` names programs that are not touched at all, by the
  # program name their manifest declares: a stop that ended the Logger before the last step could be
  # logged would be one nobody could read afterwards. The caller is never ended by its own request.
  #
  # `ended` is how many went on their own, `terminated` how many had to be made to, and `remaining`
  # how many are still there afterwards -- which is not an error, because a program that will not
  # die is not a reason to leave a disk dirty. See services/power.md.
  #
  # kAccess for a caller that is not the program declaring the `power` service. The Loader knows
  # which session asked because it minted that session; nothing in this message says who is calling.
  endPrograms @3 (scope :ProgramScope, graceMilliseconds :UInt32, keep :List(Text))
      -> (ended :UInt32, terminated :UInt32, remaining :UInt32);

  # Releases one reference taken by openObject. kNotFound for a base nothing was opened at.
  #
  # The object stays mapped. Nothing is unloaded while the process lives -- see library/loader.md
  # for what unloading would additionally have to undo.
  closeObject @2 (base :UInt64) -> ();
}

# Which programs a stop is about.
#
# A session that provides a service is a service and everything else is an app, which is the same
# distinction the Loader already draws to decide what can be opened by name. `Console` is both a
# declared service and an application; an instance somebody launched provides nothing and is an app
# here, and the declared one is a service.
enum ProgramScope {
  apps @0;
  services @1;
}

# One object the Loader has placed in a running process, as that process needs to see it.
#
# The same fields desktop::base::Module carries for an object placed before start-up, less the
# thread-local ones: an object with a PT_TLS is refused by openObject rather than described here.
struct Object {
  # What the object calls itself, which is its soname.
  name @0 :Text;

  # Where it was placed, and where its program headers landed within it. Both are addresses in the
  # calling process; nothing here means anything in the Loader.
  base @1 :UInt64;
  phdrs @2 :UInt64;
  phdrCount @3 :UInt64;

  # What has to run before anything in the object is called. The Loader cannot call into the process
  # it placed this in, so running these is the caller's, in the order they arrive.
  initArray @4 :UInt64;
  initCount @5 :UInt64;
}
