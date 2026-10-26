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
}
