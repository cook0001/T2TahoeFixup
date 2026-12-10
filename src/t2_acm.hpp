#ifndef T2_ACM_HPP
#define T2_ACM_HPP

#include <Headers/kern_patcher.hpp>
#include <stddef.h>

namespace t2fixup {

void hookAcmSymbols(KernelPatcher &patcher, size_t index, mach_vm_address_t address = 0, size_t size = 0);

} // namespace t2fixup

#endif // T2_ACM_HPP
