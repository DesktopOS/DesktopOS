@0x9d9f36790f9d6da7;

using Rpc = import "/base/rpc/desktop.capnp";

# The person's keys, which the key agent keeps and uses for programs, so that a program never holds
# a key itself. A program reaches it as the `keys` service, which speaks this interface, or the
# ssh-agent protocol for the facet `ssh-agent` (/dev/ssh-agent). The scopes the program was given
# there decide what it may use and change, and the service identifies it by the connection the
# Loader made, never by anything in a message. See services/keys.md.
interface Keys $Rpc.secret {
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

  # The password kept for a login, as Git's credential helper protocol describes one: its protocol,
  # such as https, its host, with the port if the URL names one, its path, empty unless the login
  # was kept for one, and its user name, empty for any. The first login kept with the same protocol
  # and host, the same path or none, and the same user name if one is given, answers. See
  # services/keys.md#passwords.
  #
  # kAccessDenied unless the caller was given `keys:password`, or `keys:password/<host>` for the
  # host without its port; a confined caller's first use of a login asks the person, and their
  # refusal is kAccessDenied too. kNotFound if no login matches.
  password @4 (protocol :Text, host :Text, path :Text, username :Text)
      -> (username :Text, password :Text);

  # Keeps a password for a login, replacing one kept for the same protocol, host, path and user
  # name. With `keys:manage`, always; for an SMB login (protocol "smb"), with `keys:ntlm` or
  # `keys:ntlm/<host>`, always too, since that caller may log on with it but never read it; with a
  # scope that would let the caller read it, only where none is kept, as Git's helper stores what a
  # person typed. kAccessDenied otherwise; kInvalid for an empty protocol, host, user name or
  # password, or one holding a line break.
  #
  # With `session`, the password is kept until the agent ends rather than in the store, and answers
  # for its login before one kept in the store does; keeping one in the store forgets the session's.
  keepPassword @5 (protocol :Text, host :Text, path :Text, username :Text, password :Text,
                   session :Bool) -> ();

  # Forgets the password kept for exactly this login, in the store and for the session.
  # kAccessDenied without `keys:manage`; kNotFound if none is.
  forgetPassword @6 (protocol :Text, host :Text, path :Text, username :Text) -> ();

  # Every login a password is kept for, without the passwords. kAccessDenied without `keys:manage`.
  logins @7 () -> (logins :List(Login));

  # The Wi-Fi networks' keys: every network's pairwise master key, by its name. Only the wireless
  # service may have them, with `keys:wireless`, which no other program declares and full access
  # does not carry; kAccessDenied for anyone else. See services/keys.md#wi-fi-keys.
  wirelessKeys @8 () -> (keys :List(WirelessKey));

  # Keeps a network's key, replacing the one kept for its name. kAccessDenied without
  # `keys:wireless`; kInvalid for a name of none or more than 32 bytes or a key not of 32.
  keepWirelessKey @9 (ssid :Data, key :Data) -> ();

  # Forgets a network's key. kAccessDenied without `keys:wireless`; kNotFound if none is kept.
  forgetWirelessKey @10 (ssid :Data) -> ();

  # The caller's own secret named `name`: 32 random bytes, made here the first time its application
  # asks for one by that name and kept for that application, as the Loader names it, so that an
  # application can encrypt what it keeps with a key only it is given. Another application asking
  # for the same name is given a secret of its own. See services/keys.md#secrets.
  #
  # kAccessDenied unless the caller was given `keys:secret`, or `keys:secret/<name>`, and is a
  # program secrets are kept for: the system's, or one in a bundle installed in /User/Apps. kInvalid
  # for a name that cannot be one (services/keys.md#names). kUnexpected if a new secret could not be
  # kept, in which case none is given, since what was encrypted with it could not be read again.
  secret @11 (name :Text) -> (secret :Data);

  # Every secret kept, by its application and name, without the secrets. kAccessDenied without
  # `keys:manage`.
  secrets @12 () -> (secrets :List(Secret));

  # Forgets an application's secret, after which what it encrypted with it cannot be read, and the
  # next time it asks it is given a new one. kAccessDenied without `keys:manage`; kNotFound if none
  # is kept.
  forgetSecret @13 (application :Text, name :Text) -> ();

  # The Bluetooth bonds: for each pair of a controller and a peer it bonded with, what the bond
  # holds, which the agent keeps without reading. Only the bluetooth service may have them, with
  # `keys:bluetooth`, which no other program declares and full access does not carry; kAccessDenied
  # for anyone else. See services/keys.md#bluetooth-bonds.
  bluetoothBonds @14 () -> (bonds :List(BluetoothKeys));

  # Keeps a bond, replacing the one kept for the same controller and peer. kAccessDenied without
  # `keys:bluetooth`; kInvalid for a controller not of 6 bytes, a peer not of 7, or a bond of
  # none or more than kLongestBluetoothBond bytes.
  keepBluetoothBond @15 (controller :Data, peer :Data, bond :Data) -> ();

  # Forgets a bond. kAccessDenied without `keys:bluetooth`; kNotFound if none is kept.
  forgetBluetoothBond @16 (controller :Data, peer :Data) -> ();

  # NTLMv2's answer to an SMB server's challenge ([MS-NLMP] 3.3.2), computed with the password kept
  # for a login, so the caller logs on without being given the password: the user name and domain
  # the AUTHENTICATE message names, its two responses, and the session key the session's keys
  # derive from, which is good for that session alone. `host` and `username` find the login as
  # `password` does, with protocol "smb" and no path; a kept user name of DOMAIN\USER names a
  # domain. `targetInfo` is the challenge's target information, which the response covers as given,
  # and whose timestamp, if it has one, the response is dated with. See services/keys.md#ntlm.
  #
  # kAccessDenied unless the caller was given `keys:ntlm` or `keys:password`, or either for this
  # host without its port; a confined caller's first use of a login asks the person, as for
  # `password`. kNotFound if no login matches; kInvalid for a challenge not of 8 bytes.
  ntlm @17 (host :Text, username :Text, serverChallenge :Data, targetInfo :Data)
      -> (username :Text, domain :Text, ntResponse :Data, lmResponse :Data, sessionKey :Data);
}

# A Bluetooth bond, by its controller's address, six bytes, and its peer's identity address, its
# type and then six bytes, both most significant first.
struct BluetoothKeys {
  controller @0 :Data;
  peer @1 :Data;
  bond @2 :Data;
}

# A secret kept for an application, as anyone with `keys:manage` may see it: never the secret.
struct Secret {
  # The application, as the Loader names it: its catalog name for a program in the system, its path
  # for one in an installed bundle.
  application @0 :Text;
  name @1 :Text;

  # When it was made, in seconds since the epoch.
  added @2 :Int64;
}

# A Wi-Fi network's pairwise master key, which a WPA2 passphrase and the network's name stand for.
struct WirelessKey {
  ssid @0 :Data;
  key @1 :Data;
}

# A login a password is kept for, as anyone with `keys:manage` may see it.
struct Login {
  protocol @0 :Text;
  host @1 :Text;
  path @2 :Text;
  username @3 :Text;

  # When it was kept, in seconds since the epoch.
  added @4 :Int64;

  # Whether it is kept for the session alone, until the agent ends, rather than in the store.
  session @5 :Bool;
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
