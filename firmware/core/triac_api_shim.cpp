#include "triac_api_shim.h"
#include "balansun_triac_isr.h"

void TriacReadCounters(uint32_t &inDeglitch, uint32_t &raw) {
  // Aligned 32-bit loads are atomic on Xtensa/RISC-V; no reset, so no lost edges.
  raw = IT_half_period;
  inDeglitch = IT_half_period_in;
}

int TriacGetOpenPercent() {
  return 100 - triac_delay_percent;
}
