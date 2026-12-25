@0xd3a6f1c2b7e84905;

# How a window's program comes back to it after the computer restarts, or after the program ends
# without closing it: what Window.setRestore takes, the Policy service keeps and Open.restore opens
# the program with. See services/restore.md.
struct RestoreRecord {
  # Names the window among its program's, chosen by the program and the same each time it comes
  # back, so the program can keep what else the window held under it: at most
  # window::kMaximumRestoreId letters, digits and hyphens.
  id @0 :Text;

  # What the program is started with after its name, or, where it is one instance that is running,
  # what that is handed.
  arguments @1 :List(Text);

  # What was open in the window: files and folders, given to the program again where it was given
  # them before, or a URL. Files or a URL, not both.
  files @2 :List(RestoreFile);
  url @3 :Text;
}

struct RestoreFile {
  # An absolute path without `.` or `..`.
  path @0 :Text;

  # Where in it the window was, from 1, or zero for nowhere in particular.
  line @1 :UInt32;
  column @2 :UInt32;
}
