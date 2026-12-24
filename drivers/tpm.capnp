@0xfc3212fb9c6ff8d1;

# The TPM device class: a TPM 2.0, which takes whole commands and gives whole responses, laid out
# as the TCG's TPM 2.0 Library specification lays them out. Its callers build the commands; the
# driver only carries them, and keeps one caller's objects from another's. See drivers/tpm.md.
interface Tpm {
  # Sends one command, from its tag through its last parameter, and answers with the TPM's response,
  # whole, whatever its response code: what the TPM refuses is in the response, not the call.
  #
  # The TPM is one connection's at a time. A connection's first command waits until no other
  # connection holds it, and it holds it until it closes, when the driver flushes the transient
  # objects and sessions it left loaded. A command the TPM answers with TPM_RC_RETRY or
  # TPM_RC_TESTING is sent again, as it was, for up to ten seconds.
  #
  # kInvalid for a command whose header does not give its own length, or one longer than 4096 bytes
  # or the TPM's own buffer. kTimedOut if the TPM took more than two minutes to answer, or did not follow its
  # interface's protocol in time; kUnexpected for a response that is not one.
  submit @0 (command :Data) -> (response :Data);
}
