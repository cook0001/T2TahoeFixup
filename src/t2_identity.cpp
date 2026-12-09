#include "t2_identity.hpp"
#include "t2_config.hpp"
#include "t2_manifest.hpp"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <stdint.h>
#include <string.h>

namespace t2fixup {

namespace {

using t_sysctlHandler = int (*)(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req);
using t_copyPropertyWithGUIDAndName = OSObject *(*)(const void *self, const uint8_t *guid, const char *name);

// Apple Secure Boot NVRAM GUID: 94B73556-2197-4702-82A8-3E1337DAFBFB
// Stored as RFC 4122 big-endian bytes matching XNU IODTNVRAM's uuid_parse().
constexpr uint8_t kAppleSecureBootGuid[16] = {
	0x94, 0xB7, 0x35, 0x56, 0x21, 0x97, 0x47, 0x02,
	0x82, 0xA8, 0x3E, 0x13, 0x37, 0xDA, 0xFB, 0xFB
};

sysctl_oid *hwModelOid = nullptr;
sysctl_oid *hwTargetOid = nullptr;

t_sysctlHandler orgVmmPresentHandler = nullptr;
t_sysctlHandler orgHwGenericHandler = nullptr;
t_sysctlHandler orgHwModelHandler = nullptr;
t_sysctlHandler orgHwTargetHandler = nullptr;
t_copyPropertyWithGUIDAndName orgCopyPropertyWithGUIDAndName = nullptr;

IONotifier *notifyHost = nullptr;
IONotifier *notifyACM = nullptr;

void updateRegistryPath(const char *path, OSData *bridgeData, OSData *boardData,
                        unsigned int &boardSwaps, unsigned int &bridgeSwaps) {
	IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
	if (!entry)
		return;

	if (entry->setProperty("bridge-model", bridgeData))
		++bridgeSwaps;
	if (entry->setProperty("BridgeOSHardwareModel", bridgeData))
		++bridgeSwaps;
	if (entry->setProperty("board-id", boardData))
		++boardSwaps;
	entry->release();
}

void applyPropertyPreservingType(IORegistryEntry *entry, const char *key, OSData *asData, OSString *asString) {
	OSObject *existing = entry->getProperty(key);
	OSObject *value = (existing && OSDynamicCast(OSData, existing) != nullptr)
	                      ? static_cast<OSObject *>(asData)
	                      : static_cast<OSObject *>(asString);
	entry->setProperty(key, value);
}

void applyIOServiceProperties(IORegistryEntry *entry) {
	if (!entry || state.isDormant)
		return;

	OSString *bridgeStr = OSString::withCString(state.activeBridgeModel);
	OSData *bridgeData = OSData::withBytes(state.activeBridgeModel,
	                                       static_cast<unsigned int>(strlen(state.activeBridgeModel) + 1));
	OSString *boardStr = OSString::withCString(state.activeBoardId);
	OSData *boardData = OSData::withBytes(state.activeBoardId,
	                                     static_cast<unsigned int>(strlen(state.activeBoardId) + 1));

	if (bridgeStr && bridgeData && boardStr && boardData) {
		applyPropertyPreservingType(entry, "bridge-model", bridgeData, bridgeStr);
		applyPropertyPreservingType(entry, "BridgeOSHardwareModel", bridgeData, bridgeStr);
		applyPropertyPreservingType(entry, "target-type", bridgeData, bridgeStr);
		if (entry->getProperty("board-id") != nullptr)
			applyPropertyPreservingType(entry, "board-id", boardData, boardStr);
		entry->setProperty("DeviceClass", bridgeStr);
	}

	if (bridgeStr) bridgeStr->release();
	if (bridgeData) bridgeData->release();
	if (boardStr) boardStr->release();
	if (boardData) boardData->release();
}

bool isTargetServiceName(const char *s, bool includePlatformExpert) {
	if (!s)
		return false;
	if (strcmp(s, "AppleEmbeddedOSSupportHost") == 0 ||
	    strcmp(s, "AppleEmbeddedOSSupport") == 0 ||
	    strcmp(s, "AppleEmbeddedOSDevice") == 0 ||
	    strcmp(s, "AppleCredentialManager") == 0) {
		return true;
	}
	return includePlatformExpert && strcmp(s, "IOPlatformExpertDevice") == 0;
}

bool serviceMatchingCallback(void *, void *, IOService *newService, IONotifier *) {
	if (newService && !state.isDormant) {
		const char *name = newService->getName();
		SYSLOG_COND(state.isDebug, "t2fixup", "Dynamic match notification: applying properties to %s",
		            name ? name : "unknown");
		applyIOServiceProperties(newService);
	}
	return true;
}

IONotifier *registerPublishMatch(const char *className) {
	OSDictionary *matching = IOService::serviceMatching(className);
	if (!matching)
		return nullptr;

	IONotifier *notifier = IOService::addMatchingNotification(
		gIOPublishNotification, matching, serviceMatchingCallback, nullptr, nullptr, 0);
	matching->release();
	if (notifier)
		SYSLOG("t2fixup", "Registered matching notification for %s", className);
	return notifier;
}

sysctl_oid *scanOidList(sysctl_oid_list *list, const char *name) {
	if (!list || !name)
		return nullptr;
	for (sysctl_oid *oid = SLIST_FIRST(list); oid != nullptr; oid = SLIST_NEXT(oid, oid_link)) {
		if (oid->oid_number == INT32_MIN)
			continue;
		if (oid->oid_name && strcmp(oid->oid_name, name) == 0)
			return oid;
	}
	return nullptr;
}

sysctl_oid *findChildOid(sysctl_oid_list *list, const char *name) {
	if (!list || !name)
		return nullptr;

	if (sysctl_oid *match = scanOidList(list, name))
		return match;

	// XNU chains dynamically registered OIDs under sentinel nodes (oid_number == INT32_MIN).
	for (sysctl_oid *oid = SLIST_FIRST(list); oid != nullptr; oid = SLIST_NEXT(oid, oid_link)) {
		if (oid->oid_number == INT32_MIN && oid->oid_arg1) {
			if (sysctl_oid *match = scanOidList(static_cast<sysctl_oid_list *>(oid->oid_arg1), name))
				return match;
		}
	}

	return nullptr;
}

sysctl_oid *findSysctlOid(KernelPatcher &patcher, const char *parentName, const char *childName) {
	auto *root = reinterpret_cast<sysctl_oid_list *>(patcher.solveSymbol(KernelPatcher::KernelID, "_sysctl__children"));
	if (!root) {
		patcher.clearError();
		return nullptr;
	}

	sysctl_oid *parent = findChildOid(root, parentName);
	if (!parent || (parent->oid_kind & CTLTYPE) != CTLTYPE_NODE)
		return nullptr;

	return findChildOid(static_cast<sysctl_oid_list *>(parent->oid_arg1), childName);
}

bool getCallerProcessName(sysctl_req *req, char *buf, size_t size) {
	if (!req || !req->p || !buf || size == 0)
		return false;

	buf[0] = '\0';
	proc_name(proc_pid(req->p), buf, static_cast<int>(size));
	return buf[0] != '\0';
}

bool isCallerInstaller(sysctl_req *req, char *procName, size_t size) {
	if (!req || !req->p || state.isDormant)
		return false;
	return getCallerProcessName(req, procName, size) && isInstallerProcess(procName);
}

int sysctlVmmPresent(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
	if (req && req->newptr != 0)
		return orgVmmPresentHandler ? orgVmmPresentHandler(oidp, arg1, arg2, req) : EPERM;

	char procName[64] {};
	if (isCallerInstaller(req, procName, sizeof(procName))) {
		SYSLOG_COND(state.isDebug, "t2fixup", "kern.hv_vmm_present (%s) -> spoofing 1", procName);
		int32_t v = 1;
		return SYSCTL_OUT(req, &v, sizeof(v));
	}

	if (orgVmmPresentHandler)
		return orgVmmPresentHandler(oidp, arg1, arg2, req);

	if (req) {
		int32_t v = 0;
		return SYSCTL_OUT(req, &v, sizeof(v));
	}
	return EINVAL;
}

int respondInstallerSysctlString(struct sysctl_oid *oidp, void *arg1, int arg2,
                                 struct sysctl_req *req, t_sysctlHandler fallback) {
	if (req && req->newptr != 0)
		return fallback ? fallback(oidp, arg1, arg2, req) : EPERM;

	char procName[64] {};
	if (isCallerInstaller(req, procName, sizeof(procName))) {
		const char *reply = nullptr;
		if (oidp == hwModelOid) {
			reply = kDefaultSpoofModel;
			SYSLOG_COND(state.isDebug, "t2fixup", "hw.model (%s) -> returning %s", procName, reply);
		} else if (oidp == hwTargetOid) {
			reply = state.activeBridgeModel;
			SYSLOG_COND(state.isDebug, "t2fixup", "hw.target (%s) -> returning %s", procName, reply);
		}
		if (reply)
			return SYSCTL_OUT(req, reply, strlen(reply) + 1);
	}

	return fallback ? fallback(oidp, arg1, arg2, req) : EINVAL;
}

int sysctlHwGeneric(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
	return respondInstallerSysctlString(oidp, arg1, arg2, req, orgHwGenericHandler);
}

int sysctlHwModel(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
	return respondInstallerSysctlString(oidp, arg1, arg2, req, orgHwModelHandler);
}

int sysctlHwTarget(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
	return respondInstallerSysctlString(oidp, arg1, arg2, req, orgHwTargetHandler);
}

template <typename Fn>
Fn routeSysctlHandler(KernelPatcher &patcher, Fn targetHandler, Fn hookHandler) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	auto orig = patcher.routeFunction(reinterpret_cast<mach_vm_address_t>(targetHandler),
	                                  reinterpret_cast<mach_vm_address_t>(hookHandler),
	                                  true, true, true);
#pragma clang diagnostic pop
	if (!orig || patcher.getError() != KernelPatcher::Error::NoError) {
		patcher.clearError();
		return nullptr;
	}
	return reinterpret_cast<Fn>(orig);
}

__attribute__((noinline)) OSObject *copySpoofedApBoardId(const void *self, const uint8_t *guid, const char *name) {
	char procName[64] {};
	proc_selfname(procName, sizeof(procName));
	procName[sizeof(procName) - 1] = '\0';
	if (!isApBoardIdSpoofProcess(procName))
		return orgCopyPropertyWithGUIDAndName(self, guid, name);

	OSObject *orig = orgCopyPropertyWithGUIDAndName(self, guid, name);
	if (!orig)
		return nullptr;

	auto *origData = OSDynamicCast(OSData, orig);
	if (!origData)
		return orig;

	unsigned int origLen = origData->getLength();
	if (origLen == 0 || origLen > sizeof(uint32_t))
		return orig;

	uint32_t realBoardId = 0;
	memcpy(&realBoardId, origData->getBytesNoCopy(), origLen);

	if (!state.isForced && !isDroppedApBoardId(realBoardId))
		return orig;

	uint32_t targetBoardId = resolveTargetApBoardId(state.activeBridgeModel);
	if (realBoardId == targetBoardId)
		return orig;

	unsigned int outLen = origLen;
	if (outLen < sizeof(uint32_t) && (targetBoardId >> (outLen * 8)) != 0)
		outLen = sizeof(uint32_t);

	OSData *spoofed = OSData::withBytes(&targetBoardId, outLen);
	if (!spoofed)
		return orig;

	SYSLOG("t2fixup", "IODTNVRAM ApBoardID (%s): 0x%02x -> 0x%02x (%s, %u bytes)",
	       procName, realBoardId, targetBoardId, state.activeBridgeModel, outLen);
	orig->release();
	return spoofed;
}

bool equalsBridgeModelInsensitive(const char *a, size_t aLen, const char *b) {
	size_t bLen = strlen(b);
	if (aLen != bLen)
		return false;
	for (size_t i = 0; i < aLen; ++i) {
		if (asciiLower(a[i]) != asciiLower(b[i]))
			return false;
	}
	return true;
}

__attribute__((noinline)) OSObject *copySpoofedHardwareModel(const void *self, const uint8_t *guid, const char *name) {
	char procName[64] {};
	proc_selfname(procName, sizeof(procName));
	procName[sizeof(procName) - 1] = '\0';
	if (!isApBoardIdSpoofProcess(procName))
		return orgCopyPropertyWithGUIDAndName(self, guid, name);

	OSObject *orig = orgCopyPropertyWithGUIDAndName(self, guid, name);
	if (!orig)
		return nullptr;

	const char *realStr = nullptr;
	size_t realLen = 0;
	bool isData = false;
	bool hadTrailingNul = false;

	if (auto *origData = OSDynamicCast(OSData, orig)) {
		unsigned int rawLen = origData->getLength();
		if (rawLen == 0 || rawLen > 64)
			return orig;
		realStr = static_cast<const char *>(origData->getBytesNoCopy());
		realLen = rawLen;
		hadTrailingNul = (realStr[rawLen - 1] == '\0');
		while (realLen > 0 && realStr[realLen - 1] == '\0')
			--realLen;
		isData = true;
	} else if (auto *origStr = OSDynamicCast(OSString, orig)) {
		realStr = origStr->getCStringNoCopy();
		realLen = origStr->getLength();
	} else {
		return orig;
	}

	if (!realStr || realLen == 0)
		return orig;
	if (!state.isForced && !isDroppedBridgeModel(realStr, realLen))
		return orig;
	if (equalsBridgeModelInsensitive(realStr, realLen, state.activeBridgeModel))
		return orig;

	OSObject *spoofed = nullptr;
	if (isData) {
		unsigned int outLen = static_cast<unsigned int>(strlen(state.activeBridgeModel) + (hadTrailingNul ? 1 : 0));
		spoofed = OSData::withBytes(state.activeBridgeModel, outLen);
	} else {
		spoofed = OSString::withCString(state.activeBridgeModel);
	}
	if (!spoofed)
		return orig;

	SYSLOG("t2fixup", "IODTNVRAM HardwareModel (%s): %.*s -> %s",
	       procName, static_cast<int>(realLen), realStr, state.activeBridgeModel);
	orig->release();
	return spoofed;
}

OSObject *hookCopyPropertyWithGUIDAndName(const void *self, const uint8_t *guid, const char *name) {
	if (!orgCopyPropertyWithGUIDAndName)
		return nullptr;

	if (state.isDormant || state.isNativeSupported || state.noApBoardFix ||
	    !guid || !name ||
	    memcmp(guid, kAppleSecureBootGuid, sizeof(kAppleSecureBootGuid)) != 0) {
		return orgCopyPropertyWithGUIDAndName(self, guid, name);
	}

	if (strcmp(name, "ApBoardID") == 0)
		return copySpoofedApBoardId(self, guid, name);
	if (strcmp(name, "HardwareModel") == 0)
		return copySpoofedHardwareModel(self, guid, name);

	return orgCopyPropertyWithGUIDAndName(self, guid, name);
}

} // namespace

void injectDeviceTreeProperties() {
	if (state.isDormant || !gIODTPlane)
		return;

	OSData *bridgeData = OSData::withBytes(state.activeBridgeModel,
	                                       static_cast<unsigned int>(strlen(state.activeBridgeModel) + 1));
	OSData *boardData = OSData::withBytes(state.activeBoardId,
	                                     static_cast<unsigned int>(strlen(state.activeBoardId) + 1));
	if (!bridgeData || !boardData) {
		SYSLOG("t2fixup", "Failed to allocate OSData for DeviceTree injection");
		if (bridgeData) bridgeData->release();
		if (boardData) boardData->release();
		return;
	}

	unsigned int boardSwaps = 0;
	unsigned int bridgeSwaps = 0;

	if (IORegistryEntry *root = IORegistryEntry::getRegistryRoot()) {
		if (root->setProperty("bridge-model", bridgeData))
			++bridgeSwaps;
		if (root->setProperty("BridgeOSHardwareModel", bridgeData))
			++bridgeSwaps;
		if (root->setProperty("board-id", boardData))
			++boardSwaps;
	}

	updateRegistryPath("/", bridgeData, boardData, boardSwaps, bridgeSwaps);
	updateRegistryPath("/chosen", bridgeData, boardData, boardSwaps, bridgeSwaps);
	updateRegistryPath("/efi/platform", bridgeData, boardData, boardSwaps, bridgeSwaps);

	IORegistryEntry *options = IORegistryEntry::fromPath("/options", gIODTPlane);
	if (options) {
		OSString *bridgeStr = OSString::withCString(state.activeBridgeModel);
		OSString *boardStr = OSString::withCString(state.activeBoardId);
		if (bridgeStr) {
			if (options->setProperty("bridge-model", bridgeStr))
				++bridgeSwaps;
			if (options->setProperty("BridgeOSHardwareModel", bridgeStr))
				++bridgeSwaps;
			bridgeStr->release();
		}
		if (boardStr) {
			if (options->setProperty("board-id", boardStr))
				++bridgeSwaps;
			boardStr->release();
		}
	}

	if (IORegistryIterator *iter = IORegistryIterator::iterateOver(gIODTPlane, kIORegistryIterateRecursively)) {
		while (IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, iter->getNextObject())) {
			if (entry == options)
				continue;

			bool hasBridgeModel = entry->getProperty("bridge-model") != nullptr;
			if (hasBridgeModel) {
				if (entry->setProperty("bridge-model", bridgeData))
					++bridgeSwaps;
				if (entry->setProperty("BridgeOSHardwareModel", bridgeData))
					++bridgeSwaps;
			} else if (entry->getProperty("BridgeOSHardwareModel") != nullptr) {
				if (entry->setProperty("BridgeOSHardwareModel", bridgeData))
					++bridgeSwaps;
			}
			if (entry->getProperty("board-id") != nullptr) {
				if (entry->setProperty("board-id", boardData))
					++boardSwaps;
				if (!hasBridgeModel && entry->setProperty("bridge-model", bridgeData))
					++bridgeSwaps;
			}
		}
		iter->release();
	}

	if (options)
		options->release();

	SYSLOG("t2fixup", "DeviceTree updated: boardSwap=%u bridgeSwap=%u (board=%s, bridge=%s)",
	       boardSwaps, bridgeSwaps, state.activeBoardId, state.activeBridgeModel);

	bridgeData->release();
	boardData->release();
}

void injectIOServiceProperties() {
	if (state.isDormant || !gIOServicePlane)
		return;

	unsigned int updated = 0;
	if (IORegistryIterator *iter = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
		while (IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, iter->getNextObject())) {
			const OSMetaClass *meta = entry->getMetaClass();
			const char *className = meta ? meta->getClassName() : nullptr;
			const char *entryName = entry->getName();

			bool hasBridgeProp = entry->getProperty("bridge-model") != nullptr ||
			                     entry->getProperty("BridgeOSHardwareModel") != nullptr ||
			                     entry->getProperty("target-type") != nullptr;

			if (hasBridgeProp || isTargetServiceName(className, true) || isTargetServiceName(entryName, false)) {
				applyIOServiceProperties(entry);
				++updated;
			}
		}
		iter->release();
	}

	SYSLOG("t2fixup", "IOService plane updated: %u services configured (bridge=%s, board=%s)",
	       updated, state.activeBridgeModel, state.activeBoardId);

	notifyHost = registerPublishMatch("AppleEmbeddedOSSupportHost");
	notifyACM = registerPublishMatch("AppleCredentialManager");
}

bool installSysctlHooks(KernelPatcher &patcher) {
	sysctl_oid *vmmOid = findSysctlOid(patcher, "kern", "hv_vmm_present");
	if (!vmmOid || !vmmOid->oid_handler) {
		SYSLOG("t2fixup", "kern.hv_vmm_present OID unavailable - staying dormant");
		state.isDormant = true;
		return false;
	}

	orgVmmPresentHandler = routeSysctlHandler(patcher, vmmOid->oid_handler, sysctlVmmPresent);
	if (!orgVmmPresentHandler) {
		SYSLOG("t2fixup", "Failed to hook kern.hv_vmm_present - staying dormant to prevent firmware mismatch");
		state.isDormant = true;
		return false;
	}
	SYSLOG("t2fixup", "Hooked kern.hv_vmm_present successfully");

	hwModelOid = findSysctlOid(patcher, "hw", "model");
	hwTargetOid = findSysctlOid(patcher, "hw", "target");

	if (!hwModelOid || !hwModelOid->oid_handler) {
		SYSLOG("t2fixup", "hw.model OID unavailable; skipping model spoof");
		return true;
	}

	t_sysctlHandler modelHandler = hwModelOid->oid_handler;
	t_sysctlHandler targetHandler = hwTargetOid ? hwTargetOid->oid_handler : nullptr;

	if (modelHandler == targetHandler) {
		orgHwGenericHandler = routeSysctlHandler(patcher, modelHandler, sysctlHwGeneric);
		if (!orgHwGenericHandler) {
			SYSLOG("t2fixup", "Failed to hook shared sysctl handler for hw.model/hw.target");
			return true;
		}
		SYSLOG("t2fixup", "Hooked shared sysctl handler for hw.model and hw.target");
		return true;
	}

	orgHwModelHandler = routeSysctlHandler(patcher, modelHandler, sysctlHwModel);
	if (!orgHwModelHandler)
		SYSLOG("t2fixup", "Failed to hook hw.model sysctl handler");
	if (targetHandler) {
		orgHwTargetHandler = routeSysctlHandler(patcher, targetHandler, sysctlHwTarget);
		if (!orgHwTargetHandler)
			SYSLOG("t2fixup", "Failed to hook hw.target sysctl handler");
	}

	SYSLOG("t2fixup", "Hooked sysctl hw.model (target=%s)", targetHandler ? "active" : "absent");
	return true;
}

void installNvramHooks(KernelPatcher &patcher) {
	if (state.noApBoardFix) {
		SYSLOG("t2fixup", "IODTNVRAM ApBoardID override disabled via -t2noapboardfix");
		return;
	}

	KernelPatcher::RouteRequest req(
		"__ZNK9IODTNVRAM27copyPropertyWithGUIDAndNameEPKhPKc",
		hookCopyPropertyWithGUIDAndName,
		orgCopyPropertyWithGUIDAndName);
	if (patcher.routeMultiple(KernelPatcher::KernelID, &req, 1)) {
		SYSLOG("t2fixup", "Hooked IODTNVRAM::copyPropertyWithGUIDAndName (target ApBoardID=0x%02x, HardwareModel=%s)",
		       resolveTargetApBoardId(state.activeBridgeModel), state.activeBridgeModel);
	} else {
		SYSLOG("t2fixup", "Failed to hook IODTNVRAM::copyPropertyWithGUIDAndName (%d)", patcher.getError());
		patcher.clearError();
		orgCopyPropertyWithGUIDAndName = nullptr;
	}
}

} // namespace t2fixup
