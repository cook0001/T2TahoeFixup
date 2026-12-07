#ifndef T2_IDENTITY_HPP
#define T2_IDENTITY_HPP

#include <Headers/kern_patcher.hpp>

namespace t2fixup {

void injectDeviceTreeProperties();
void injectIOServiceProperties();
bool installSysctlHooks(KernelPatcher &patcher);
void installNvramHooks(KernelPatcher &patcher);

} // namespace t2fixup

#endif // T2_IDENTITY_HPP
