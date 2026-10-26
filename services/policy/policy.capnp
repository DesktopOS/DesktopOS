@0xa7f61323010bd8ec;

using Rpc = import "/base/rpc/desktop.capnp";
using Loader = import "/loader.capnp";

# What a person has approved applications to do, which this service alone keeps and changes, asking
# on the trusted path. A program reaches it as the `policy` service; the scopes it was given there
# decide which calls it may make, and the service identifies it by the connection the Loader made,
# never by anything in a message. See services/policy.md.
interface Policy {
  # What the installed application whose program is at `program`, such as /User/Apps/Doom/Doom, may
  # have of what its manifest declares, to open it with (Loader.launch's `approval`). The first time,
  # and whenever its manifest declares something the person has not answered, this shows its review
  # sheet on the trusted path and answers once they choose; otherwise it answers at once.
  #
  # kAccessDenied unless the caller was given `policy:open`, which only the Open service is, and
  # for an application the person did not let have everything when it declares nothing; kInvalid
  # for a path that is not an installed bundle's program; kNotFound for one whose manifest cannot be
  # read; kCanceled when the person chose not to open it, which records nothing; kNoCall when no
  # sheet could be shown.
  review @0 (program :Text) -> (approval :Loader.Approval);

  # Keeps a file the person chose for `application` in a file dialog, named as the Loader names it
  # to its services, and answers the token that gives it to that program again in a later run. A
  # file already kept for it keeps its first token, and becomes writable if `write` is set. The
  # token is empty for a program nothing is kept for: one outside the system and the installed
  # bundles (services/open.md#saved-grants).
  #
  # kAccessDenied without `policy:open`; kInvalid for a path a file view could not hold.
  keepFile @1 (application :Text, path :Text, write :Bool) -> (token :Text);

  # The file `token` names for `application`, as keepFile kept it. kAccessDenied without
  # `policy:open`; kNotFound for a token never kept for that program, or since forgotten.
  redeemFile @2 (application :Text, token :Text) -> (path :Text, write :Bool);

  # Forgets the file `token` names for `application`, so it gives nothing again, as the program
  # asks through Open.forget. What a running program sees is left as it is. Errors as for
  # redeemFile.
  forgetFile @3 (application :Text, token :Text) -> ();
}
