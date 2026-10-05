// getrrsetbyname() in place of openbsd-compat's, which sends its own DNS queries through the
// res_* functions the C library does not have. The network service's resolver answers address
// lookups only, so there are no SSHFP records to find: VerifyHostKeyDNS sees none. See README.md.
#include "includes.h"

#include <stdlib.h>

#include "getrrsetbyname.h"

int getrrsetbyname(const char *hostname, unsigned int rdclass, unsigned int rdtype,
                   unsigned int flags, struct rrsetinfo **res) {
  (void)hostname;
  (void)rdclass;
  (void)rdtype;
  (void)flags;
  *res = NULL;
  return ERRSET_FAIL;
}

void freerrset(struct rrsetinfo *rrset) { free(rrset); }
