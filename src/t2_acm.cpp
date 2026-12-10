#include "t2_acm.hpp"
#include "t2_config.hpp"

#include <sys/proc.h>
#include <string.h>

namespace t2fixup {

namespace {

constexpr uint32_t kEOSDeviceTypeNoCoprocessor = 0;
constexpr uint32_t kEOSDeviceTypeCoprocessor2 = 0x20000;

using t_getEOSDeviceType = uint32_t (*)();
using t_shouldJoinPMtree = bool (*)(void *self);

t_getEOSDeviceType orgGetEOSDeviceType = nullptr;
t_shouldJoinPMtree orgShouldJoinPMtreeOnSEPManager = nullptr;

uint32_t hookGetEOSDeviceType() {
	if (state.isNativeSupported || state.isDormant || state.noAcmFix) {
		return orgGetEOSDeviceType ? orgGetEOSDeviceType() : kEOSDeviceTypeCoprocessor2;
	}

	char procName[64] {};
	proc_selfname(procName, sizeof(procName));
	procName[sizeof(procName) - 1] = '\0';

	if (procName[0] == '\0' || strcmp(procName, "kernel_task") == 0) {
		SYSLOG_COND(state.isDebug, "t2fixup", "getEOSDeviceType: returning 0 (software fallback) for %s",
		            procName[0] ? procName : "kernel");
		return kEOSDeviceTypeNoCoprocessor;
	}

	SYSLOG_COND(state.isDebug, "t2fixup", "getEOSDeviceType: returning 0x20000 (Coprocessor2) for userland %s", procName);
	return kEOSDeviceTypeCoprocessor2;
}

bool hookShouldJoinPMtreeOnSEPManager(void *self) {
	if (state.isNativeSupported || state.isDormant || state.noAcmFix) {
		return orgShouldJoinPMtreeOnSEPManager ? orgShouldJoinPMtreeOnSEPManager(self) : true;
	}

	SYSLOG_COND(state.isDebug, "t2fixup", "shouldJoinPMtreeOnSEPManager: returning false (software fallback)");
	return false;
}

} // namespace

void hookAcmSymbols(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (state.noAcmFix)
		return;

	if (!orgGetEOSDeviceType) {
		KernelPatcher::RouteRequest req("__ZN14ACMKernelUtils16getEOSDeviceTypeEv",
		                                hookGetEOSDeviceType, orgGetEOSDeviceType);
		if (patcher.routeMultiple(index, &req, 1, address, size)) {
			SYSLOG("t2fixup", "Hooked ACMKernelUtils::getEOSDeviceType (id=%zu)", index);
		} else {
			auto err = patcher.getError();
			if (index != KernelPatcher::KernelID) {
				SYSLOG("t2fixup", "Failed to hook ACMKernelUtils::getEOSDeviceType in kext (%d)", err);
			}
			patcher.clearError();
			orgGetEOSDeviceType = nullptr;
		}
	}

	if (!orgShouldJoinPMtreeOnSEPManager) {
		KernelPatcher::RouteRequest req("__ZNK22AppleCredentialManager28shouldJoinPMtreeOnSEPManagerEv",
		                                hookShouldJoinPMtreeOnSEPManager, orgShouldJoinPMtreeOnSEPManager);
		if (patcher.routeMultiple(index, &req, 1, address, size)) {
			SYSLOG("t2fixup", "Hooked AppleCredentialManager::shouldJoinPMtreeOnSEPManager (id=%zu)", index);
		} else {
			auto err = patcher.getError();
			if (index != KernelPatcher::KernelID) {
				SYSLOG("t2fixup", "Failed to hook shouldJoinPMtreeOnSEPManager in kext (%d)", err);
			}
			patcher.clearError();
			orgShouldJoinPMtreeOnSEPManager = nullptr;
		}
	}
}

} // namespace t2fixup
