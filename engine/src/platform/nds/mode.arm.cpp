#include "diag_nds.h"

namespace diag {

__attribute__((naked, noreturn)) void leave_exception(void (*)()) {
    asm volatile("mrs r1, cpsr\n"
                 "bic r1, r1, #0xdf\n"
                 "orr r1, r1, #0x1f\n"
                 "msr cpsr_c, r1\n"
                 "bx r0\n");
}

}
