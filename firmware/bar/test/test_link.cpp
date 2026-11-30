#include <stdio.h>
#include "../link_logic.h"
using namespace barlink;

static int fails = 0;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

int main() {
  const uint8_t bridge[6] = {0xF0, 0x9E, 0x9E, 0xB2, 0x3D, 0x38};
  const uint8_t yeti[6]   = {0x44, 0xB1, 0x76, 0x5F, 0xB4, 0x28};

  CHECK(judge(bridge, bridge, 12, false) == RX_TAKE);
  CHECK(judge(yeti, bridge, 12, false) == RX_NOT_BRIDGE);
  CHECK(judge(nullptr, bridge, 12, false) == RX_NOT_BRIDGE);

  // Every byte counts: one differing byte anywhere is a different sender.
  for (int i = 0; i < 6; i++) {
    uint8_t near[6];
    memcpy(near, bridge, 6);
    near[i] ^= 1;
    CHECK(judge(near, bridge, 12, false) == RX_NOT_BRIDGE);
  }

  // A stranger is a stranger whatever else is true of the packet.
  CHECK(judge(yeti, bridge, 12, true) == RX_NOT_BRIDGE);
  CHECK(judge(yeti, bridge, 1470, false) == RX_NOT_BRIDGE);

  // Lengths. 240 is the bridge's longest line; ESP-NOW v2 can carry 1470.
  CHECK(judge(bridge, bridge, 1, false) == RX_TAKE);
  CHECK(judge(bridge, bridge, MAX_LINE, false) == RX_TAKE);
  CHECK(judge(bridge, bridge, MAX_LINE + 1, false) == RX_BAD_LENGTH);
  CHECK(judge(bridge, bridge, 1470, false) == RX_BAD_LENGTH);
  CHECK(judge(bridge, bridge, 0, false) == RX_BAD_LENGTH);
  CHECK(judge(bridge, bridge, -1, false) == RX_BAD_LENGTH);

  CHECK(judge(bridge, bridge, 12, true) == RX_BUSY);

  if (fails) { printf("%d failed\n", fails); return 1; }
  puts("all bar link tests passed");
  return 0;
}
