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
  # An application declaring a single instance that is already running is given the intent and
  # the entry's arguments there instead, and nothing is started: `delivered` is set and there is no
  # process (services/open.md#single-instances). The same holds for files, plumb and url.
  #
  # `kept`, when not empty, names an entry the application keeps for itself by its id instead
  # (keepEntry), and `entry` is then ignored; such an entry opens it as one of its manifest's does.
  #
  # With `behind`, the application may not bring its window forward, which leaves the focus where it
  # is, for a caller that goes on being used itself. Its window goes to the caller's own workspace,
  # if it was lent one (Compositor.lendWorkspace).
  #
  # kNotFound for a path no installed application has, or an entry it does not have; kAccessDenied
  # for a file the caller does not see; kInvalid for an intent past the bounds below; kCanceled
  # when the person declined to open it on its review sheet; kBusy when a running instance has
  # left the openings it was given unread.
  #
  # For a caller in a remote session, a program that runs in a terminal is given a second one in the
  # session instead of a Terminal's window, and `attached` is set: the caller's own terminal is
  # given over to it until it ends, so the caller waits for the process
  # (services/ssh.md#a-second-terminal). kNotReady when the session has no terminal; kBusy while
  # another program has it; kTimedOut when it does not answer; and kRemote for an application that
  # would have to be reviewed first.
  application @0 (path :Text, entry :Text, intent :Intent, kept :Text, behind :Bool)
      -> (process :UInt32 $Rpc.handle(process), delivered :Bool, attached :Bool);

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
  #
  # A command line always starts a process, even of an application declaring a single instance,
  # since only the program knows what its arguments mean: one that should not run twice claims its
  # instance as it starts (`claim`).
  command @1 (arguments :List(Text), terminal :Bool) -> (process :UInt32 $Rpc.handle(process));

  # Shows a file dialog in `dialog`, a dialog of one of the caller's windows that the caller made
  # with Window.dialog and passes on, and answers once the person chooses a file or closes it. The
  # caller can then reach the file chosen, at `path`, as it reaches any other: with Open, to read;
  # with Save, to write or make, where the person agreed to replace one that exists, or to give the
  # program a startup file the namespace protects. The file goes on the application's recent
  # documents, which `recent` gives again in a later run, except a protected file saved, which is
  # given for this run only (services/open.md#recent-documents). A dialog the person closes fails
  # with kCanceled; one whose caller closes its connection first is closed too.
  #
  # With Folder, the person chooses a folder, which the caller sees whole, to read, or with `write`
  # to change as well, and which an application sees every time it is opened from then on, until
  # the person revokes it on the Privacy page (services/open.md#chosen-folders).
  # The dialog refuses a folder that holds applications' data. `application`, which only a caller
  # given `open:folders` may name, as the Privacy page's Add Folder does, chooses the folder for
  # that application rather than the caller, kept for its next opening; the caller sees nothing.
  # applications::kLinux names Linux, which sees the folder from the guest's next start.
  #
  # `dialog` is a dialog of one of the caller's windows (Window.dialog), or a window of its own.
  # `title` is its caption, "Open", "Save As" or "Choose Folder" when empty. It starts in the folder
  # `path` names, or the folder of the file it names with that file selected; `name` is the name a
  # Save starts with, and `filters` the kinds of file it offers, the first chosen at the start.
  #
  # kAccessDenied for `application` without `open:folders`; kInvalid for no dialog, or for
  # `application` with another mode or naming no application.
  choose @2 (dialog :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"), mode :DialogMode,
             title :Text, path :Text, name :Text, filters :List(DialogFilter), write :Bool,
             application :Text)
      -> (path :Text);

  # This application's recent documents, the files and folders a file dialog, a drop or an opening
  # gave it, most recently given first, each given to it again, as it was given, by the time this
  # answers: so an Open Recent menu, or reopening what was open, needs nothing kept by the
  # application. Empty for a program that is not an application. See
  # services/open.md#recent-documents.
  recent @3 () -> (files :List(RecentFile));

  # Forgets `path` from this application's recent documents, or all of them when `path` is empty,
  # so that `recent` does not give it again, as a Clear Recent command would. What the program sees
  # now is left as it is. kNotFound when nothing was forgotten.
  forgetRecent @4 (path :Text) -> ();

  # The types of `files`, each an absolute path the caller sees, and the installed applications
  # that open them all, first the one `files` would choose: the person's choice for their type, or
  # the application that opens it most particularly (services/open.md#choosing-an-application).
  # `type` is the nearest type they all conform to, which `description` names for people. Each
  # file's type is found by a helper that sees only them (services/open.md#the-sniffer).
  #
  # kAccessDenied for a file the caller does not see; kNotFound for one that is not there; kInvalid
  # for a path that is not absolute or more than Intent's kMaximumFiles.
  handlers @5 (files :List(Text))
      -> (types :List(Text), type :Text, description :Text, handlers :List(Handler));

  # Opens `files` with the installed application `application` names, as Handler.application
  # names one, or with the first of `handlers` when it is empty, giving it an intent of the files
  # and their type as `application` gives one. Answers with the process and the application. With
  # `tab`, its window opens as a tab beside the caller's, where a person is using that.
  #
  # kNotFound when no installed application opens them, or `application` names one that does not;
  # the rest as for handlers and application.
  files @6 (files :List(IntentFile), application :Text, tab :Bool)
      -> (process :UInt32 $Rpc.handle(process), application :Text, delivered :Bool);

  # Routes text a person selected, as Super+Shift+O sends it: the first of the person's plumbing rules
  # whose pattern matches all of `text` makes a URL or a file from it, and the application chosen
  # for the URL's scheme or the file's type opens it (services/open.md#plumbing). A relative file is
  # taken from `folder`, an absolute path, when the caller gives one. `program`, when not zero, is
  # the session of a program the caller launched, such as a Terminal's shell, whose files the text
  # names: a file must be one it sees rather than one the caller does. Answers with the process,
  # the application, and the URL or file it was given.
  #
  # kInvalid for text that is empty, longer than kMaximumPlumb bytes (user-include/open/intent.h)
  # or holds a control character
  # once the space around it is trimmed, or a folder that is not an absolute path; kNotFound when no
  # rule matches, the file is not there, or nothing installed opens it; kAccessDenied for a file
  # the program does not see, or a `program` the caller did not launch.
  plumb @7 (text :Text, folder :Text, program :UInt64)
      -> (process :UInt32 $Rpc.handle(process), application :Text, url :Text, file :Text,
          delivered :Bool);

  # Opens `url` as a plumbed URL is opened, with no rule between: the application the person chose
  # for its scheme, if it declares the scheme, or else one that does, the system's before bundles,
  # then by name, given an intent of the URL. A browser opens a link it does not show this way.
  # Answers with the process and the application.
  #
  # kInvalid for a URL with no scheme, longer than Intent's kMaximumUrl or holding a control
  # character; kNotFound when nothing installed opens its scheme; kCanceled as for `application`.
  url @8 (url :Text)
      -> (process :UInt32 $Rpc.handle(process), application :Text, delivered :Bool);

  # The installed applications that open URLs of `url`'s scheme, first the one url would choose,
  # as handlers lists those for files: so a browser asking whether to open a link elsewhere can
  # name the application. Empty when nothing installed opens it. kInvalid as for url.
  urlHandlers @9 (url :Text) -> (handlers :List(Handler));

  # Gives the running program `session` files another running program, `grantor`, sees, as the
  # compositor gives a program the files a person dropped on its window
  # (services/windows.md#drag-and-drop). Each is given as the grantor sees it, read only where it may
  # only read and to change where `write` asks and it may, to the program and to what it launched
  # that sees what it sees, until they end. Nothing is kept for a later run.
  #
  # kAccessDenied unless the caller was given `open:give`, which only the compositor declares, or
  # for a file the grantor does not wholly see; kNotFound for a program that has ended; kInvalid for
  # no files, more than window::kMaximumDragFiles (user-include/window/drag.h), or a path that is not
  # absolute or holds `.` or `..`. See services/open.md#dropped-files.
  give @10 (session :UInt64, grantor :UInt64, files :List(GivenFile)) -> ();

  # Whether the running program `session` may offer `files` as its own, cut, copied or dragged
  # (window::kClipboardFiles), as the compositor asks before a window offers them
  # (services/windows.md#files-cut-and-copied): whether it sees each whole, and may change those
  # `write` marks, as a cut or a drag that may move them asks. A program that sees the whole
  # namespace may offer any.
  #
  # kAccessDenied unless the caller was given `open:give`, for a file the program does not wholly
  # see or may not change as asked, and for one in /tmp where the program has a private /tmp;
  # kNotFound for a program that has ended; kInvalid for no files, a path named twice, or one that
  # is not absolute or holds `.` or `..`.
  sees @12 (session :UInt64, files :List(GivenFile)) -> ();

  # Makes the caller the running instance of its application, which must declare
  # `"instances": "single"`, as a program started some other way than by the Open service does as
  # it starts: later openings of the application arrive on `openings`, one Opening a message, until
  # the program closes it or ends. If the application already has a running instance, `opening`
  # is given to it as an opening would be, its files as the caller sees them, `delivered` is set,
  # and the caller, having nothing left to do, ends. See services/open.md#single-instances.
  #
  # `rejoin` is for an instance whose `openings` closed because the Open service started again: it
  # never delivers, and answers kBusy when another instance has claimed the application since.
  #
  # kInvalid for a caller that is not an application or whose application does not declare a single
  # instance, or for an opening past Intent's bounds; kAccessDenied for a file the caller does not
  # see; kBusy as above, or when the running instance has left its openings unread; kExists when the
  # caller holds the instance already, through openings it reads itself, which stay as they are.
  claim @11 (opening :Opening, rejoin :Bool)
      -> (openings :UInt32 $Rpc.handle(channel), delivered :Bool);

  # Keeps `entry` as one of this application's launch entries, as a browser keeps one for each web
  # application installed in it: the launcher lists it beside those its manifest declares, and
  # opens this application with its arguments, as one of those (services/open.md#kept-entries). An
  # entry only ever opens the application that kept it, so it gives nothing the application did not
  # have. One kept already with the same id is replaced. It is kept until the application forgets
  # it or a person removes it on the Privacy page.
  #
  # kAccessDenied unless the caller is an application opened as itself, or one the Loader started,
  # given `open:entries`; kInvalid for an entry past a manifest entry's bounds (LaunchEntry in
  # services/loader/manifest.h), an id empty, longer than KeptEntry::kMaximumId bytes or holding a
  # control character, or an icon past the bounds below; kExists for a name a program of the
  # system's has, or one of its entries; kOutOfBounds when the application keeps as many as it may
  # (KeptEntry::kPerApplication). kInvalid too for more types and extensions together than
  # Opens::kMaximumTypes, or more schemes than Opens::kMaximumSchemes (services/loader/manifest.h);
  # a type, an extension or a scheme the system has no use for is left out rather than refused.
  keepEntry @13 (entry :KeptEntry) -> ();

  # Forgets the entry this application keeps as `id`, as when the web application it opened is
  # removed. kAccessDenied as for keepEntry; kNotFound if it keeps no such entry.
  forgetEntry @14 (id :Text) -> ();

  # The entries this application keeps, in the order each was first kept, without their icons, and
  # with what each opens as it was kept. kAccessDenied as for keepEntry.
  entries @15 () -> (entries :List(KeptEntry));

  # Starts the installed bundle whose program is at `path` as the tunnel provider its manifest's
  # `tunnel` section declares, with that section's arguments, as the network service does for each
  # one that is turned on (services/network.md#providers). It is opened as itself, as `application`
  # opens one, reviewed first in the same way, with no window expected and no Terminal, so its
  # output goes to the log. One an earlier call started that is still running is ended first, since
  # whoever asks again has lost hold of it.
  #
  # The process handle can also ask the program to stop, through its attention object, and end it.
  #
  # kAccessDenied unless the caller was given `open:tunnel`, which only the network service
  # declares, or when the person did not approve the program's use of `network:tunnel`; kNotFound
  # for a path no installed tunnel provider has; kCanceled as for `application`; kNotReady once the
  # machine has begun to stop.
  tunnel @16 (path :Text) -> (process :UInt32 $Rpc.handle(process));

  # Opens `application`, as Compositor.asleep names what a sleeping window is for, to come back to
  # the window with the restore id `id`. It is opened as itself with what its window's restore record
  # holds, which it alone could have put there, or with nothing where there is none: its arguments,
  # URL and files, of which it is given again those it was given before (services/open.md#recent-documents).
  # An application of a single instance that is running is given the opening instead, which sets
  # `delivered`. It does not come forward: the window is where it was.
  #
  # kAccessDenied unless the caller was given `open:restore`, which only the Shell declares; kInvalid
  # for an `id` that cannot be one; kNotFound for an application that is not installed; and otherwise
  # as `application` fails. See services/restore.md.
  restore @17 (application :Text, id :Text)
      -> (process :UInt32 $Rpc.handle(process), delivered :Bool);

  # Starts what runs the host's commands that the applications of a Linux guest ask for with
  # `desktop`, `linux --serve`, as VmManager does once the person has allowed the guest them
  # (services/vms.md#desktop-commands-of-applications). It is opened as itself, with no window and
  # no Terminal, and asks VmManager for the commands (VmManager.serve). `guest` is Linux as its
  # programs are named, applications::kLinux or an isolated guest's.
  #
  # The process handle can also end it. kAccessDenied unless the caller was given `open:linux`,
  # which only VmManager declares; kInvalid for another `guest`.
  linux @18 (guest :Text) -> (process :UInt32 $Rpc.handle(process));

  # Runs a command line as `command` does with `terminal`, in the remote session `session` and on its
  # terminal, as the SSH server does for a client's `run` (services/ssh.md#run). `pages` and `event`
  # are the end of the terminal programs have, as Ssh.terminal gives one, `type` and `color` its TERM
  # and COLORTERM. A program that opens windows is started as well, with the terminal for its
  # output.
  #
  # The process handle can also tell the program of what happens at its terminal. kAccessDenied
  # unless the caller was given `open:remote`, which only the SSH server declares; kInvalid for no
  # session; kRemote for a program that would have to be reviewed first; and otherwise as `command`
  # fails.
  remoteCommand @19 (arguments :List(Text), session :UInt64, pages :UInt32 $Rpc.handle(pageset),
                     event :UInt32 $Rpc.handle(event), type :Text, color :Text)
      -> (process :UInt32 $Rpc.handle(process));
}

# A launch entry an application keeps for itself (Open.keepEntry). The bounds are
# open::kMaximumEntryPictures and open::kMaximumEntryPicture (user-include/open/intent.h).
struct KeptEntry {
  # The application's own name for it, which it is replaced and forgotten by: at most 128 bytes,
  # without control characters.
  id @0 :Text;

  # The row the launcher shows, as a manifest's launch entry writes it: its name, the arguments the
  # application is opened with and other words it is found by.
  name @1 :Text;
  arguments @2 :List(Text);
  keywords @3 :List(Text);

  # Its icon, drawn 16 units square, as pictures at up to kMaximumEntryPictures sizes, each square,
  # a different size and at most kMaximumEntryPicture pixels a side; empty for the generic one.
  icon @4 :List(IconPicture);

  # What the entry opens, as a manifest's `opens` declares it: media types, the extensions of files
  # whose types it opens too, and URL schemes, which Open.files, Open.url and plumbing may open with
  # the entry, giving the application its arguments and the intent, after every application that
  # declares them (services/open.md#kept-entries). The service keeps the types of the system's
  # registry that `types` names and that `extensions`, without the dot, name, and the schemes
  # written as a manifest's are, in lower case; what it keeps, which Open.entries answers with,
  # lists those types and no extensions.
  types @5 :List(Text);
  extensions @6 :List(Text);
  schemes @7 :List(Text);
}

# An icon at one size in pixels: premultiplied BGRA, four bytes a pixel, row after row with nothing
# between, as drawing::Picture holds one.
struct IconPicture {
  width @0 :UInt32;
  height @1 :UInt32;
  pixels @2 :Data;
}

# One of an application's recent documents (Open.recent).
struct RecentFile {
  path @0 :Text;

  # Whether it may be changed.
  write @1 :Bool;
}

# A file Open.give hands to a program.
struct GivenFile {
  # An absolute path without `.` or `..`.
  path @0 :Text;

  # Whether the program may change it, where the grantor may.
  write @1 :Bool;
}

# An installed application that opens files of a type, as its manifest's `opens` declares.
struct Handler {
  # Its identity, which the person's choices and Open.files name it by: its name for a system
  # program, its program's path for an installed bundle.
  application @0 :Text;

  # Its name as people see it.
  name @1 :Text;

  # Whether the person chose it for the type, rather than the system.
  chosen @2 :Bool;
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

# What a running instance of a single-instance application is given each time it is opened again
# (Open.claim, services/open.md#single-instances), and what every program the Open service starts
# finds as kIntentStartupHandle's first message. desktop::open::Instance reads them.
struct Opening {
  intent @0 :Intent;

  # The arguments the program would have been started with: its own launch entry's, as the
  # launcher chose it, or those a claimant of its own application was started with. Never anything
  # a caller of the Open service passes, so a program can trust them as its own. Empty in the first
  # opening, whose arguments the program was started with.
  arguments @1 :List(Text);

  # The id of the window the application is to come back to, one of its own that is asleep, which its
  # window opened with it takes the place of (Compositor.createWindow's `restore`); empty for any
  # other opening. See services/restore.md.
  restore @2 :Text;

  # As an application of a single instance starts, the ids of all its windows that are asleep, that
  # one among them, for an application that opens them together, as a browser does. Empty in later
  # openings.
  asleep @3 :List(Text);
}

struct IntentFile {
  # An absolute path without `.` or `..`.
  path @0 :Text;

  # Whether the program may change it.
  write @1 :Bool;

  # Where in it to start, counted from 1, or 0 for nowhere in particular, as a plumbed path:line
  # names one.
  line @2 :UInt32;
  column @3 :UInt32;
}

enum DialogMode {
  open @0;
  save @1;
  folder @2;
}

# A kind of file a dialog offers: a name to show and the extensions it matches, without dots.
struct DialogFilter {
  name @0 :Text;
  extensions @1 :List(Text);
}

# What the Open service asks Sniffer, the helper that reads what the service does not parse itself,
# as one message on the helper's startup channel. See services/open.md#the-sniffer.
struct Examination {
  # The registry of file types, as /Desktop/Data/Types.json holds it, which the helper is given
  # rather than shown, so that what it sees is only the files.
  registry @0 :Text;

  # The files whose types are wanted, absolute paths it sees.
  files @1 :List(Text);

  # Text to match against `patterns`, ECMAScript regular expressions each of which must match all
  # of it: the person's plumbing rules', in order.
  text @2 :Text;
  patterns @3 :List(Text);
}

# What Sniffer answers on the same channel.
struct Findings {
  # One for each of Examination's files: its type, or empty for a file that is not there.
  types @0 :List(Text);

  # The index of the first pattern that matches the text, or -1 for none, and what its groups
  # matched, the whole text first, each empty for a group that took no part.
  rule @1 :Int32 = -1;
  captures @2 :List(Text);
}
