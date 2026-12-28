@0xa7f61323010bd8ec;

using Rpc = import "/base/rpc/desktop.capnp";
using Loader = import "/loader.capnp";
using Open = import "/open.capnp";
using Restores = import "/restore.capnp";

# What a person has approved applications to do, which this service alone keeps and changes, asking
# on the trusted path. A program reaches it as the `policy` service; the scopes it was given there
# decide which calls it may make, and the service identifies it by the connection the Loader made,
# never by anything in a message. See services/policy.md.
interface Policy {
  # What the installed application whose program is at `program`, such as /User/Apps/Doom/Doom, may
  # have of what its manifest declares, to open it with (Loader.launch's `approval`). The first time,
  # whenever its manifest declares something the person has not answered, and whenever the bundle
  # changed since it was last opened (services/policy.md#changed-applications), this shows its
  # review sheet on the trusted path and answers once they choose; otherwise it answers at once.
  #
  # `remote` says it is opened from a remote session (Provider.connect's `remote`), which nobody at the
  # computer answers for: kRemote then takes the place of every sheet, here and in the calls below that
  # take it, and nothing is kept.
  #
  # kAccessDenied unless the caller was given `policy:open`, which only the Open service is, or asks
  # about a Linux tool (services/vms.md#linux-tools) with `policy:vms`, as VmManager does, and for
  # an application the person did not let have everything when it declares nothing; kInvalid for a
  # path that is not an installed bundle's program; kNotFound for one whose manifest cannot be read;
  # kCanceled when the person chose not to open it, which records nothing; kNoCall when no sheet
  # could be shown.
  review @0 (program :Text, remote :Bool) -> (approval :Loader.Approval);

  # Puts `files`, given to `application` by a file dialog, a drop or an opening, on its list of
  # recent documents, named as the Loader names it to its services: each goes to the top, and one
  # already there becomes writable if it is given to write now (`used` is ignored). An application
  # keeps at most policy::Recents::kPerApplication (32), past which the one given longest ago goes.
  # Nothing is kept for a program outside the system and the installed bundles
  # (services/open.md#recent-documents).
  #
  # kAccessDenied without `policy:open`; kInvalid for a path a file view could not hold, or more
  # than 64 files.
  keepRecent @1 (application :Text, files :List(KeptFile)) -> ();

  # The recent documents of `application`, most recently given first, leaving out and forgetting
  # any that is no longer there. kAccessDenied without `policy:open`.
  recent @2 (application :Text) -> (files :List(KeptFile));

  # Forgets `path` from the recent documents of `application`, or every one of them when `path` is
  # empty, so it is not given again, as the program asks through Open.forgetRecent or a person does
  # on the Privacy page. What a running program sees is left as it is. kAccessDenied without
  # `policy:open` or `policy:manage`; kNotFound when nothing was forgotten.
  forgetRecent @3 (application :Text, path :Text) -> ();

  # The calls below are the Privacy page's in Settings, the one holder of `policy:manage`, and fail
  # with kAccessDenied without it. They only take away: anything given is given on a review sheet
  # or in a file dialog, forgetFolder too. What they take away applies from the application's next
  # start.

  # Every application anything is kept for but its entries: its answers, its recent documents and
  # the folders chosen for it, ordered by name; and every answer about the person's keys, by sandbox.
  list @4 () -> (applications :List(Kept), keys :List(KeyAnswer));

  # Declines what was approved for `program`, so its next start does without it. kNotFound if it
  # was not approved.
  revoke @5 (program :Text, item :Item) -> ();

  # Forgets every answer for `program`, so its review sheet asks again the next time it is opened.
  # kNotFound if none are kept.
  forgetAnswers @6 (program :Text) -> ();

  # Whether programs in the sandbox `sandbox` may use one of the person's keys, which the key agent
  # identifies as `key` (ssh: and an SSH key's fingerprint) and calls `name`, for `application`, the
  # program asking; or, for a program in no sandbox, whether it may use the key this once. The first
  # time a sandbox asks for a key, this shows the key sheet on the trusted path and keeps the answer;
  # after that it answers at once. `every`, for a key added to be confirmed at each use (ssh-add -c),
  # shows the sheet whatever was answered before unless it was Don't Allow, and keeps nothing.
  # Escape and the sheet closing refuse the use and keep nothing. See services/policy.md#keys.
  #
  # kAccessDenied unless the caller was given `policy:keys`, which only the key agent is; kInvalid
  # for an empty key; kRemote for a `remote` use nothing kept answers; kNoCall when no sheet could be
  # shown.
  useKey @7 (sandbox :Text, application :Text, key :Text, name :Text, every :Bool, remote :Bool)
      -> (allowed :Bool);

  # Forgets the answer about `key` for `sandbox`, so that the next use asks again, as the Privacy
  # page's Ask Again does. kAccessDenied without `policy:manage`; kNotFound if none is kept.
  forgetKey @8 (sandbox :Text, key :Text) -> ();

  # Keeps a folder the person chose for `application` in a Choose Folder dialog, named as the Loader
  # names it to its services, which it then sees whenever it is opened
  # (services/open.md#chosen-folders): to read, and to change where `write` says. A folder already
  # kept for it is kept once, writable if either says so. `kept` is false for a program nothing is
  # kept for, one outside the system and the installed bundles. One for Linux
  # (applications::isLinux) or a Linux tool is kept as a folder approved on its sheet is, which
  # `guestAccess` gives and `folders` does not.
  #
  # kAccessDenied without `policy:open`; kInvalid for a path a file view could not hold; kOutOfBounds
  # when the application keeps as many folders as it may already (policy::Folders::kPerApplication).
  keepFolder @9 (application :Text, path :Text, write :Bool) -> (kept :Bool);

  # The folders kept for `application`, which the Open service gives it as it opens it.
  # kAccessDenied without `policy:open`.
  folders @10 (application :Text) -> (folders :List(KeptFolder));

  # Forgets a folder kept for `application`, as the Privacy page's Revoke does, so it is not seen
  # from the application's next start. kAccessDenied without `policy:manage`; kNotFound if it is not
  # kept.
  forgetFolder @11 (application :Text, path :Text) -> ();

  # Shows the pairing sheet on the trusted path for a Bluetooth pairing the person asked for with
  # `device`, named as it advertises itself: `passkey`, six digits, to type on the device, with
  # Cancel, or with `compare`, to compare with the number the device shows, with Cancel and Pair.
  # Answers true for Pair, or once endPairing closes the sheet; false for Cancel, Escape or the
  # sheet closing. The passkey is shown nowhere else. See services/policy.md#bluetooth-pairing.
  #
  # kAccessDenied unless the caller was given `policy:bluetooth`, which only the bluetooth service
  # is; kInvalid for a passkey above 999999; kBusy while this connection's sheet is open; kNoCall
  # when no sheet could be shown.
  pairDevice @12 (device :Text, passkey :UInt32, compare :Bool) -> (paired :Bool) $Rpc.secret;

  # Closes the sheet pairDevice showed on this connection, or is about to, as its pairing ended:
  # the device took the passkey, or the pairing failed. Nothing happens without one.
  # kAccessDenied without `policy:bluetooth`.
  endPairing @13 () -> ();

  # Keeps `entry` for `application`, named as the Loader names it to its services, which the
  # application catalog then lists as a launch entry opening it (services/open.md#kept-entries): one
  # the application keeps already with the entry's id is replaced. `icon`, when not empty, is an
  # icon set holding the entry's icon under applications::kKeptIcon, as drawing::Icons::pictured
  # writes one; it is kept beside the entries under a name made from what it holds, so entries with
  # the same picture share one. The entry's own `icon` is ignored, and empty in what entries
  # answers, and so are its `extensions`, which the Open service has made types of.
  #
  # kAccessDenied without `policy:open`; kInvalid for a program nothing is kept for, an entry
  # loader::checkKeptEntry refuses or an icon set that does not open or holds no such icon;
  # kOutOfBounds when the application keeps as many as it may already
  # (loader::KeptEntry::kPerApplication).
  keepEntry @14 (application :Text, entry :Open.KeptEntry, icon :Data) -> ();

  # The entries kept for `application`, in the order each was first kept. kAccessDenied without
  # `policy:open`.
  entries @15 (application :Text) -> (entries :List(Open.KeptEntry));

  # Forgets the entry kept for `application` as `id`, as the application asks through
  # Open.forgetEntry. kAccessDenied without `policy:open`; kNotFound if it keeps no such entry.
  forgetEntry @16 (application :Text, id :Text) -> ();

  # Shows the boot file sheet on the trusted path, asking whether `application`, named as the Loader
  # names it, may change `path`, a file a person just chose for it to save on a boot partition,
  # whose volume is labeled `volume`. Answers true for Allow; false for Don't Allow, Escape or the
  # sheet closing. Nothing is kept, so each choosing asks. See services/policy.md#boot-files.
  #
  # kAccessDenied without `policy:open`; kInvalid for an empty path; kNoCall when no sheet could be
  # shown.
  bootFile @17 (application :Text, path :Text, volume :Text) -> (allowed :Bool);

  # What is approved for the Linux guest whose answers are kept for `guest`, applications::kLinux,
  # an isolated one's (applications::isLinux) or a Linux tool's program, which VmManager gives it as
  # it starts: the folders, in the order they were approved, whether it may reach the local network
  # and the internet, and otherwise the hosts of the internet it may, as a use names them
  # (<network/hosts.h>), and whether it may use game controllers. kAccessDenied without
  # `policy:vms`; kInvalid for another `guest`. See services/policy.md#linux.
  guestAccess @18 (guest :Text)
      -> (folders :List(KeptFolder), local :Bool, internet :Bool, hosts :List(Text),
          controllers :Bool);

  # Whether the guest may use the folder `path`: true if an approved folder holds it, even one it may
  # only read, false if it was declined, and otherwise what the person answers on the folder sheet,
  # shown on the trusted path and kept, which lets the guest read and change it. Escape and the sheet
  # closing are false and keep nothing. With `network`, the sheet also asks what of the network the
  # guest may reach, where nothing kept answers it: each of `hosts`, or with none, the local network
  # and the internet, unless it was given hosts before. An empty `path` asks about those alone, and
  # `shared` is then false.
  #
  # kAccessDenied without `policy:vms`; kInvalid for a path a file view could not hold, another
  # `guest` or a host no use may name; kRemote for a `remote` caller something is unanswered for;
  # kNoCall when no sheet could be shown.
  shareFolder @19 (guest :Text, path :Text, network :Bool, hosts :List(Text), remote :Bool)
      -> (shared :Bool);

  # Forgets everything kept for an isolated guest, as VmManager removes it. kAccessDenied without
  # `policy:vms`; kInvalid for another `guest`.
  forgetGuest @20 (guest :Text) -> ();

  # Whether the Linux guest may use the computer's game controllers: what was answered before, or
  # what the person answers on a sheet of its own, shown on the trusted path and kept. Escape and
  # the sheet closing are false and keep nothing.
  #
  # kAccessDenied without `policy:vms`; kInvalid for a Linux tool or another `guest`; kNoCall when
  # no sheet could be shown.
  useControllers @21 (guest :Text) -> (allowed :Bool);

  # Whether the applications of the Linux guest may run the host's commands with `desktop`, under the
  # `Inspect` profile (services/vms.md#desktop-commands-of-applications), asked and kept as
  # useControllers is, and failing as it does.
  useDesktop @28 (guest :Text) -> (allowed :Bool);

  # The three calls below are the compositor's, the one holder of `policy:windows`, and fail with
  # kAccessDenied without it. It keeps here what brings each window's program back to it, where no
  # other program writes. See services/restore.md.

  # Keeps `restore` for the window of `application`, as the Loader names it to its services, that
  # `restore.id` names, in place of what was kept for that window. An application keeps at most
  # policy::Restores::kPerApplication (64), past which the one kept longest ago goes. kInvalid for
  # a record past window/restore.h's bounds.
  keepWindow @22 (application :Text, restore :Restores.RestoreRecord) -> ();

  # Forgets what was kept for a window, as it closes for good. kNotFound if nothing was.
  forgetWindow @23 (application :Text, id :Text) -> ();

  # Forgets what was kept for every window but these, as the compositor starts with the windows it
  # had. kInvalid for more than 1024.
  retainWindows @24 (windows :List(WindowName)) -> ();

  # What was kept for the window `id` names, to open its program with. kAccessDenied without
  # `policy:open`; kNotFound if nothing was.
  window @25 (application :Text, id :Text) -> (restore :Restores.RestoreRecord);

  # The ids of the windows of `application` something is kept for, the one kept longest ago first.
  # kAccessDenied without `policy:open`.
  windows @26 (application :Text) -> (ids :List(Text));

  # Asks the person to change settings the caller may not write, for a coding agent to propose with
  # `Settings propose`: at most policy::kMostProposed (10), each a single value of a system setting
  # whose schema lets it be proposed. The settings sheet says who asks, the Linux guest the caller acts
  # for where it does (Provider.connect's `guest`), and what each setting is and would become. It is
  # shown once a person is at the window the caller runs in (Compositor.attend). Change writes them all.
  # `problem` is a sentence for whoever runs the caller where the outcome is `refused` or `failed`.
  # The caller's connection closing withdraws it. See services/policy.md#proposed-settings.
  #
  # kAccessDenied without `policy:propose`; kRemote from a remote session; kBusy while the same asker
  # has another one waiting; kNoCall when no sheet could be shown.
  propose @27 (changes :List(ProposedSetting)) -> (outcome :ProposalOutcome, problem :Text);

  # Whether other computers may log in to this one, and with which keys, as the Settings window's
  # Remote Login page shows it and the SSH server follows it. Answered at once when `seen` is not
  # the current generation, and otherwise once it changes. See services/policy.md#remote-login.
  #
  # This and the calls below are for a caller given `policy:manage`, Settings, or `policy:ssh`, the
  # SSH server, each kAccessDenied without the one it names.
  remoteLogin @29 (seen :UInt32) -> (generation :UInt32, login :RemoteLogin);

  # Turns it on, once the person agrees on the trusted path, or off, at once. Settings'.
  #
  # Here and in the two calls below, kCanceled when the person did not agree, kRemote for a caller in
  # a remote session where they would be asked, and kNoCall when no sheet could be shown; nothing
  # has changed then. kUnexpected if it could not be kept.
  enableRemoteLogin @30 (enabled :Bool) -> ();

  # With `tunnels`, only what comes through a VPN may log in, and otherwise the local network too,
  # which the person is asked about where it was not so while Remote Login is on. Settings'.
  limitRemoteLogin @31 (tunnels :Bool) -> ();

  # Lets the key on `line`, a line of a .pub file, log in as `name`, or changes what it may do if it
  # already can: under the sandbox profile `profile`, and with `run` starting programs as themselves
  # (services/ssh.md#run). The person is asked for a key that could not log in, and for one given
  # more than it has. Settings'.
  #
  # `problem` is a sentence for the person when the key, its name or the profile will not do, and
  # empty once it is kept.
  keepRemoteKey @32 (line :Text, name :Text, profile :Text, run :Bool) -> (problem :Text);

  # Lets the key `key`, as RemoteKey has it, log in no more. kNotFound if it could not. Settings'.
  removeRemoteKey @33 (key :Text) -> ();

  # What the key a client offers may do, as SSH sends the key, for the SSH server to go on to have
  # the client prove it holds it. kNotFound for a key that may not log in, or while Remote Login is
  # off; kAccessDenied for one this computer's key agent holds, which every program here could use.
  # The SSH server's.
  #
  # With `adding` the key is not kept, so `key` says nothing, but addRemoteComputer waits for one:
  # once the client has proved it holds it, offerRemoteKey asks the person.
  admitRemoteKey @34 (key :Data) -> (key :RemoteKey, adding :Bool);

  # Notes that `key` logged in from `address`, and answers once its session is to end: the person ended
  # it, took the key away or turned Remote Login off. The session is listed until then, or until the
  # caller closes the connection it made this call on, which it does when the session ends by itself.
  # kNotFound at once if the key is no longer kept. The SSH server's.
  remoteSession @35 (key :Text, address :Text) -> ();

  # Names the key this computer proves itself with to those who log in, as SSH sends keys, for as
  # long as the caller keeps the connection it made this call on. The SSH server's.
  serveRemoteLogin @36 (key :Data) -> ();

  # Ends the session `session`, as RemoteSession numbers it. kNotFound if it has ended. Settings'.
  endRemoteSession @37 (session :UInt64) -> ();

  # Waits two minutes for a client to offer a key that is not kept, asks the person about the first,
  # and lets it log in if they agree, as `name`, or without one as the address it came from, and with
  # `profile` and `run` as keepRemoteKey has them. `problem` is as there. The caller closing its
  # connection ends the wait. Settings'.
  #
  # kTimedOut if none was offered, kCanceled if the person did not agree, kBusy while another waits,
  # and kRemote for a caller in a remote session.
  addRemoteComputer @38 (name :Text, profile :Text, run :Bool) -> (problem :Text);

  # Asks the person about `key`, which a client at `address` has proved it holds, for
  # addRemoteComputer, and answers what it may do once they agree. The caller closing its connection
  # withdraws the question. kNotFound if nothing waits for a key, kCanceled if they did not agree,
  # and kAccessDenied if it could not be kept. The SSH server's.
  offerRemoteKey @39 (key :Data, address :Text) -> (key :RemoteKey);
}

# Who may log in to this computer from another. See services/policy.md#remote-login.
struct RemoteLogin {
  enabled @0 :Bool;

  # Whether only what comes through a VPN may.
  tunnels @1 :Bool;
  keys @2 :List(RemoteKey);

  # The fingerprint of this computer's own key, for a person to compare with what the other computer
  # shows, or empty while the server is not running.
  fingerprint @3 :Text;

  # Who is logged in, oldest first.
  sessions @4 :List(RemoteSession);
}

struct RemoteSession {
  session @0 :UInt64;

  # The key it logged in with and that key's name, the address it came from, and when it began, in
  # seconds since 1970.
  key @1 :Text;
  name @2 :Text;
  address @3 :Text;
  began @4 :Int64;
}

struct RemoteKey {
  # The public key, its type and its base64 as a .pub file has them, which names it.
  key @0 :Text;
  name @1 :Text;
  fingerprint @2 :Text;

  # The sandbox profile it runs under, and whether it may start programs as themselves.
  profile @3 :Text;
  run @4 :Bool;

  # When it was added and last logged in, in seconds since 1970, and the address it came from; zero
  # and empty if it never has.
  added @5 :Int64;
  used @6 :Int64;
  address @7 :Text;
}

# One setting as Policy.propose asks for it: its key, as `Settings` names it, and its value as
# `Settings set` takes one.
struct ProposedSetting {
  key @0 :Text;
  value @1 :Text;
}

# What became of a proposal.
enum ProposalOutcome {
  # Every setting has the value proposed, which some may have had already.
  changed @0;

  # The person chose not to, or closed the sheet.
  declined @1;

  # One may not be proposed, or cannot have that value. Nothing was asked.
  refused @2;

  # The person agreed, and they could not all be written.
  failed @3;
}

# A window as its application and the id its restore record gives it name it.
struct WindowName {
  application @0 :Text;
  id @1 :Text;
}


# A folder a person chose for an application, which it sees whenever it is opened.
struct KeptFolder {
  path @0 :Text;
  write @1 :Bool;
}

# An answer about one of the person's keys for one sandbox, as useKey kept it.
struct KeyAnswer {
  sandbox @0 :Text;
  key @1 :Text;
  name @2 :Text;
  allowed @3 :Bool;

  # When it was answered, in seconds since the epoch.
  answered @4 :Int64;

  # Who asked and what the key is, in the key sheet's words.
  asker @5 :Text;
  text @6 :Text;
}

# One thing a review sheet asks about: a `uses` entry or a folder of `files`.
struct Item {
  kind @0 :Kind;
  enum Kind {
    use @0;
    folder @1;
  }

  # The `uses` entry or the folder's path.
  name @1 :Text;

  # Whether a folder is changed as well as read.
  write @2 :Bool;

  # What it allows, in the words the review sheet uses. Ignored in a request.
  text @3 :Text;
}

# What is kept for one application, as the Loader names it: an installed bundle's program by its
# path, a system program by its name.
struct Kept {
  application @0 :Text;
  approved @1 :List(Item);
  declined @2 :List(Item);
  recent @3 :List(KeptFile);
  folders @4 :List(KeptFolder);
}

# One of an application's recent documents: a file or folder it was given.
struct KeptFile {
  path @0 :Text;
  write @1 :Bool;

  # When it was last given, in seconds since the epoch.
  used @2 :Int64;
}
