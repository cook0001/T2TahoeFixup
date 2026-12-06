#ifndef T2_VFS_HPP
#define T2_VFS_HPP

#include <Headers/kern_patcher.hpp>

namespace t2fixup {

void installVfsHooks(KernelPatcher &patcher);

} // namespace t2fixup

#endif // T2_VFS_HPP
