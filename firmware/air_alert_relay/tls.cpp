#include "app.h"
#include "ca_roots.h"

const char* caRoots() { return CA_ROOTS; }

void tlsApply(NetworkClientSecure& client) {
  if (cfg.tlsVerify)
    client.setCACert(CA_ROOTS);
  else
    client.setInsecure();
  client.setHandshakeTimeout(8);
}
