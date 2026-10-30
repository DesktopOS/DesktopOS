@0x9d9f36790f9d6da7;

using Rpc = import "/base/rpc/desktop.capnp";

# The person's keys, which the key agent keeps and uses for programs, so that a program never holds
# a key itself. A program reaches it as the `keys` service, which speaks this interface, or the
# ssh-agent protocol for the facet `ssh-agent` (/dev/ssh-agent). The scopes the program was given
# there decide what it may use and change, and the service identifies it by the connection the
# Loader made, never by anything in a message. See services/keys.md.
interface Keys {
  # The SSH keys the caller may sign with, ordered by name: all of them with `keys:ssh` or
  # `keys:manage`, and the one named by each `keys:ssh/<name>`.
  list @0 () -> (keys :List(PublicKey));

  # Makes an SSH key named `name`, which is kept and used here and never leaves the agent, and
  # answers it. `bits` is an RSA key's modulus, 3072 if zero, and is ignored for the other types.
  #
  # kAccessDenied without `keys:manage`; kInvalid for a name that cannot be one
  # (services/keys.md#names) or bits out of range; kExists for a name a key already has.
  generate @1 (name :Text, type :KeyType, bits :UInt32) -> (key :PublicKey);

  # Forgets the key named `name`. kAccessDenied without `keys:manage`; kNotFound if none is.
  remove @2 (name :Text) -> ();

  # Renames a key, which leaves every scope naming its old name without it. kAccessDenied without
  # `keys:manage`; kNotFound if none is named `name`; kInvalid for a name `to` cannot be; kExists
  # if another key is named `to`.
  rename @3 (name :Text, to :Text) -> ();
}

enum KeyType {
  ed25519 @0;
  ecdsaP256 @1;
  ecdsaP384 @2;
  ecdsaP521 @3;
  rsa @4;
}

# One SSH key, as anyone may see it: never its private parts.
struct PublicKey {
  name @0 :Text;
  type @1 :KeyType;
  bits @2 :UInt32;

  # The public key as a line of authorized_keys: its type, its blob in base64 and its name.
  line @3 :Text;

  # SHA256: and the blob's digest in base64, as ssh-keygen -l prints it.
  fingerprint @4 :Text;

  # When it was added, in seconds since the epoch.
  added @5 :Int64;

  # When it is forgotten, in seconds since the epoch, or zero for never (ssh-add -t).
  expires @6 :Int64;

  # Whether each use asks the person first (ssh-add -c).
  confirm @7 :Bool;
}
