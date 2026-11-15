@0xfe6a785485d03ea8;

# Shares on other machines, which SmbFs connects over SMB 3.1.1 and mounts under /Volumes through
# Vfs.attach, logging on with the logins the key agent keeps. A program reaches it as the `smb`
# service. See services/smb.md.
#
# Outcomes the server or the network decide are answered as an NTSTATUS in `status` rather than as
# a failed call, so whoever asked can say why in a person's terms (<smb/status.h>); zero is success.
interface Shares {
  # Connects the share an smb:// URL names (<smb/url.h>) and mounts it, answering where. A share
  # already connected for the URL's host, port, user and share answers where it is. With `encrypt`,
  # everything sent to the share is encrypted, whether or not the server asks; a server that
  # encrypts nothing answers STATUS_NOT_SUPPORTED. With `save`, a share connected is added to those
  # connected again at startup (system.shares). A URL naming no share is kInvalid.
  connect @0 (url :Text, encrypt :Bool, save :Bool) -> (status :UInt32, target :Text);

  # Unmounts and disconnects the share mounted at `target`, a path under /Volumes. Files open on it
  # fail with kCanceled. kNotFound if no share is mounted there.
  disconnect @1 (target :Text) -> ();

  # The shares connected, in the order they were.
  connected @2 () -> (shares :List(Connected));

  # The shares holding files that the server an smb:// URL names lists, without connecting any.
  list @3 (url :Text) -> (status :UInt32, shares :List(Listed));

  # Logs on to the server an smb:// URL names, as its user, with a password a person typed, and once
  # the server accepts it, has the key agent keep it for that login, which connect and list then
  # log on with: for the session alone, or in the agent's store with `remember`. Nothing is kept
  # for a password the server refuses (STATUS_LOGON_FAILURE). kInvalid for a URL naming no user or
  # an empty password. See services/smb.md#logging-on.
  logOn @4 (url :Text, password :Text, remember :Bool) -> (status :UInt32);
}

struct Connected {
  # smb://USER@HOST[:PORT]/SHARE, the source the namespace lists the mount as.
  source @0 :Text;
  target @1 :Text;
  encrypted @2 :Bool;
}

struct Listed {
  name @0 :Text;
  remark @1 :Text;
}
