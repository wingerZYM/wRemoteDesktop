// Test-only launcher. The caller supplies a new private HOME for each client.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cert.h>
#include <nss.h>
#include <pk11pub.h>
#include <seccomp.h>

static int trust_test_ca(const char* path) {
  char pem[8192];
  FILE* file = fopen(path, "rb");
  if (!file)
    return 0;
  size_t size = fread(pem, 1, sizeof(pem), file);
  fclose(file);
  // Never open an existing trust store.
  if (!size || size == sizeof(pem) || mkdir(".pki", 0700) ||
      mkdir(".pki/nssdb", 0700) ||
      NSS_InitReadWrite("sql:.pki/nssdb") != SECSuccess)
    return 0;
  PK11SlotInfo* slot = PK11_GetInternalKeySlot();
  CERTCertificate* ca = CERT_DecodeCertFromPackage(pem, size);
  CERTCertTrust trust;
  int ok =
      slot && ca && PK11_InitPin(slot, NULL, "") == SECSuccess &&
      PK11_ImportCert(slot, ca, CK_INVALID_HANDLE, "wrd-test", PR_FALSE) ==
          SECSuccess &&
      CERT_DecodeTrustString(&trust, "C,,") == SECSuccess &&
      CERT_ChangeCertTrust(CERT_GetDefaultCertDB(), ca, &trust) == SECSuccess;
  if (ca)
    CERT_DestroyCertificate(ca);
  if (slot)
    PK11_FreeSlot(slot);
  return NSS_Shutdown() == SECSuccess && ok;
}

static int block_udp(void) {
  const int families[] = {AF_INET, AF_INET6};
  scmp_filter_ctx filter = seccomp_init(SCMP_ACT_ALLOW);
  if (!filter)
    return 0;
  for (int i = 0; i < 2; ++i) {
    if (seccomp_rule_add(filter, SCMP_ACT_ERRNO(EACCES), SCMP_SYS(socket), 2,
                         SCMP_A0(SCMP_CMP_EQ, families[i]),
                         SCMP_A1(SCMP_CMP_MASKED_EQ, 15, SOCK_DGRAM))) {
      seccomp_release(filter);
      return 0;
    }
  }
  int result = seccomp_load(filter);
  seccomp_release(filter);
  if (result)
    return 0;
  for (int i = 0; i < 2; ++i) {
    if (socket(families[i], SOCK_DGRAM | SOCK_CLOEXEC, 0) != -1 ||
        errno != EACCES)
      return 0;
  }
  return 1;
}

int main(int argc, char** argv) {
  if (argc < 3 || !getenv("HOME") || chdir(getenv("HOME")) ||
      !trust_test_ca(argv[1]) || !block_udp())
    return 1;
  FILE* pid = fopen(".pki/client.pid", "wx");
  if (!pid || fprintf(pid, "%ld\n", (long)getpid()) < 0 || fclose(pid))
    return 1;
  execv(argv[2], argv + 2);
  return 1;
}
