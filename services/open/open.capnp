@0xb810117e0f6cf110;

using Rpc = import "/base/rpc/desktop.capnp";

# Opening programs as themselves, and giving them files a person chooses: the broker and the
# powerbox of security.md, which a program reaches as the `open` service. The service identifies
# its caller by the connection the Loader made, never by anything in a message. See
# services/open.md.
interface Open {
  # Opens an installed application as itself, as the desktop's launcher does: bounded by its own
  # declaration rather than the caller's authority, and seeing what an opened program sees (see
  # library/loader.md#opened-programs). `path` is an entry's path in the application catalog
  # (user-include/applications/catalog.h), and `entry` names one of that program's launch entries,
  # whose arguments it is started with, or is empty for none. The program is given `intent`, whose
  # files must be ones the caller sees, since they are added to what the program sees. The process
  # handle can wait for it and read its exit code.
  #
  # A bundle installed in /User/Apps is opened with what the person approved of its declaration,
  # which the Policy service asks on its review sheet the first time (services/policy.md).
  #
  # kNotFound for a path no installed application has, or an entry it does not have; kAccessDenied
  # for a file the caller does not see; kInvalid for an intent past the bounds below; kCanceled
  # when the person declined to open it on its review sheet.
  application @0 (path :Text, entry :Text, intent :Intent)
      -> (process :UInt32 $Rpc.handle(process));

  # Runs a command line as a person typing it in the launcher would: `arguments` name the program,
  # as a bare name or an absolute path, and what it is given, without expansion. With `terminal`, a
  # program that opens no windows runs in a Terminal of its own, as the launcher's Run row asks;
  # without, its output goes to the log. The program is opened as itself, as `application` opens
  # one, with no intent, and a name that starts an installed bundle is reviewed as it is there. The
  # process handle can wait for it and read its exit code.
  #
  # kAccessDenied unless the caller was given `open:command`, which only the system's manifests can
  # give: arguments are a way to drive a program, so only the desktop passes them. kNotFound for a
  # program that cannot be started; kCanceled as for `application`.
  command @1 (arguments :List(Text), terminal :Bool) -> (process :UInt32 $Rpc.handle(process));

  # Shows a file dialog in `dialog`, a dialog of one of the caller's windows that the caller made
  # with Window.dialog and passes on, and answers once the person chooses a file or closes it. The
  # caller can then reach the file chosen, at `path`, as it reaches any other: with Open, to read;
  # with Save, to write or make, where the person agreed to replace one that exists. `token` gives
  # the same file to this program again in a later run (see redeem); it is empty for a program that
  # is not an application, one outside the system and the installed bundles, for which nothing is
  # kept (services/open.md#saved-grants). A dialog the person closes
  # fails with kCanceled; one whose caller closes its connection first is closed too.
  #
  # `title` is its caption, "Open" or "Save As" when empty. It starts in the folder `path` names,
  # or the folder of the file it names with that file selected; `name` is the name a Save starts
  # with, and `filters` the kinds of file it offers, the first chosen at the start.
  choose @2 (dialog :UInt32 $Rpc.handle(channel), mode :DialogMode, title :Text, path :Text,
             name :Text, filters :List(DialogFilter))
      -> (path :Text, token :Text);

  # Gives this program a file chosen for it in an earlier run again, as choose gave it. kNotFound
  # for a token that was never given to this program, or has been forgotten.
  redeem @3 (token :Text) -> (path :Text, write :Bool);

  # Forgets a token, so it gives nothing again. What the program sees now is left as it is.
  # kNotFound as for redeem.
  forget @4 (token :Text) -> ();
}

# What an opened program is given to act on, in place of arguments, which it takes with
# desktop::open::takeIntent (user-include/open/intent.h), where kMaximumUrl and kMaximumFiles are.
# Every part may be empty.
struct Intent {
  # A URL to show, such as a page or a settings domain (settings:system.display). At most
  # kMaximumUrl bytes.
  url @0 :Text;

  # Files and folders to act on, which the program sees as they are given: at most kMaximumFiles.
  files @1 :List(IntentFile);

  # What kind of document the files are, as a media type, when the caller knows.
  type @2 :Text;
}

struct IntentFile {
  # An absolute path without `.` or `..`.
  path @0 :Text;

  # Whether the program may change it.
  write @1 :Bool;
}

enum DialogMode {
  open @0;
  save @1;
}

# A kind of file a dialog offers: a name to show and the extensions it matches, without dots.
struct DialogFilter {
  name @0 :Text;
  extensions @1 :List(Text);
}
