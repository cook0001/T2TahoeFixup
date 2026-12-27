#include "t2_identity.hpp"
#include "t2_config.hpp"
#include "t2_manifest.hpp"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <stdint.h>
#include <string.h>

namespace t2fixup {

namespace {

using t_sysctlHandler = int (*)(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req);
using t_copyPropertyWithGUIDAndName = OSObject *(*)(const void *self, const uint8_t *guid, const char *name);
using t_efiNvramCopyProperty = OSObject *(*)(const void *self, const OSSymbol *aKey, bool bypassPermission);
using t_img4FirmwareExecute = void (*)(void *fw, const void *chip, const void *nonce);

// Apple Secure Boot NVRAM GUID: 94B73556-2197-4702-82A8-3E1337DAFBFB
// Apple Vendor NVRAM GUID:      4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14
// Stored as RFC 4122 big-endian bytes matching XNU IODTNVRAM's uuid_parse().
constexpr uint8_t kAppleSecureBootGuid[16] = {
	0x94, 0xB7, 0x35, 0x56, 0x21, 0x97, 0x47, 0x02,
	0x82, 0xA8, 0x3E, 0x13, 0x37, 0xDA, 0xFB, 0xFB
};
constexpr uint8_t kAppleVendorGuid[16] = {
	0x4D, 0x1E, 0xDE, 0x05, 0x38, 0xC7, 0x4A, 0x6A,
	0x9C, 0xC6, 0x4B, 0xCC, 0xA8, 0xB3, 0x8C, 0x14
};

constexpr int32_t kPolicyGateUnknown = 0;
constexpr int32_t kPolicyGateAllowed = 1;
constexpr int32_t kPolicyGateBlocked = 2;

sysctl_oid *hwModelOid = nullptr;
sysctl_oid *hwProductOid = nullptr;
sysctl_oid *hwTargetOid = nullptr;

t_sysctlHandler orgVmmPresentHandler = nullptr;
t_sysctlHandler orgHwModelHandler = nullptr;
t_sysctlHandler orgHwProductHandler = nullptr;
t_sysctlHandler orgHwTargetHandler = nullptr;
t_copyPropertyWithGUIDAndName orgCopyPropertyWithGUIDAndName = nullptr;
t_efiNvramCopyProperty orgEfiNvramCopyProperty = nullptr;
t_img4FirmwareExecute orgImg4FirmwareExecute = nullptr;

// Non-relaxed x86 Cryptex1 chip descriptors used by apfs.kext when validating
// down-level Safari Cryptexes (volume_type 3/4), resolved from AppleImage4.
const void *sChipCryptex1BootX86 = nullptr;
const void *sChipCryptex1GenericX86 = nullptr;
constexpr size_t kImg4ThreadSlots = 8;
thread_t sImg4CryptexThreads[kImg4ThreadSlots] {};
// Slot 0 is reserved for PID 1 (dyld/libignition) so early-boot Cryptex1/downlevel
// mounting cannot be evicted by other threads; slots 1..kImg4ThreadSlots-1 track
// non-PID-1 threads that fell back to legacy apticket.j214kap.im4m.
thread_t sImg4LegacyFallbackThreads[kImg4ThreadSlots] {};
uint32_t sImg4LegacyFallbackEvict = 0;

// Persistent kext-owned spoof objects so AppleEFINVRAM::getProperty() callers
// (which immediately release() the object returned by copyProperty() and assume
// the backing cache holds >= 1 reference) never observe a use-after-free.
// Bank 0 caches the active target profile's ApBoardID; bank 1 caches the legacy
// j214kap (0x3E) fallback ApBoardID so the two values never collide.
OSData *sSpoofApBoardData[2][5] {}; // [legacyBank][0..3 -> lengths 1..4, 4 -> length 8]
OSData *sSpoofModelData[2][2] {}; // [uppercase][hadTrailingNul]
OSString *sSpoofModelString[2] {}; // [uppercase]
const OSSymbol *sSecureBootPolicyKey = nullptr;
int32_t sSecureBootPolicyGate = kPolicyGateUnknown;
bool sLoggedPolicyAbsent = false;

IONotifier *notifyHost = nullptr;
IONotifier *notifyACM = nullptr;

void updateRegistryPath(const char *path, OSData *bridgeData, OSData *boardData,
                        unsigned int &boardSwaps, unsigned int &bridgeSwaps) {
	IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
	if (!entry)
		return;

	if (bridgeData) {
		if (entry->setProperty("bridge-model", bridgeData))
			++bridgeSwaps;
		if (entry->setProperty("BridgeOSHardwareModel", bridgeData))
			++bridgeSwaps;
	}
	if (boardData && entry->setProperty("board-id", boardData))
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
	if (!entry || state.isDormant || (!state.spoofBridgeModel && !state.spoofBoardId))
		return;

	if (state.spoofBridgeModel) {
		OSString *bridgeStr = OSString::withCString(state.activeBridgeModel);
		OSData *bridgeData = OSData::withBytes(state.activeBridgeModel,
		                                       static_cast<unsigned int>(strlen(state.activeBridgeModel) + 1));
		if (bridgeStr && bridgeData) {
			applyPropertyPreservingType(entry, "bridge-model", bridgeData, bridgeStr);
			applyPropertyPreservingType(entry, "BridgeOSHardwareModel", bridgeData, bridgeStr);
			applyPropertyPreservingType(entry, "target-type", bridgeData, bridgeStr);
			entry->setProperty("DeviceClass", bridgeStr);
		}
		if (bridgeStr) bridgeStr->release();
		if (bridgeData) bridgeData->release();
	}

	if (state.spoofBoardId && entry->getProperty("board-id") != nullptr) {
		OSString *boardStr = OSString::withCString(state.activeBoardId);
		OSData *boardData = OSData::withBytes(state.activeBoardId,
		                                     static_cast<unsigned int>(strlen(state.activeBoardId) + 1));
		if (boardStr && boardData)
			applyPropertyPreservingType(entry, "board-id", boardData, boardStr);
		if (boardStr) boardStr->release();
		if (boardData) boardData->release();
	}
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
	// proc_selfname() reads the 32-char p->p_name needed to distinguish reverse-DNS
	// XPC helpers such as com.apple.MobileSoftwareUpdate.UpdateBrainService from
	// unrelated com.apple.Mobile* daemons, whereas proc_name() truncates to 16-char p_comm.
	int pid = proc_pid(req->p);
	if (pid == proc_selfpid()) {
		proc_selfname(buf, static_cast<int>(size));
	} else {
		proc_name(pid, buf, static_cast<int>(size));
	}
	buf[size - 1] = '\0';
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
	if (!oidp || (oidp != hwModelOid && oidp != hwProductOid && oidp != hwTargetOid) || state.isDormant)
		return fallback ? fallback(oidp, arg1, arg2, req) : (req && req->newptr != 0 ? EPERM : EINVAL);

	if (req && req->newptr != 0)
		return fallback ? fallback(oidp, arg1, arg2, req) : EPERM;

	if (!req || !req->p)
		return fallback ? fallback(oidp, arg1, arg2, req) : EINVAL;

	int pid = proc_pid(req->p);
	char procName[64] {};
	getCallerProcessName(req, procName, sizeof(procName));

	if (oidp == hwModelOid || oidp == hwProductOid) {
		if (isHwModelSysctlProcess(procName)) {
			const char *reply = state.activeModel;
			SYSLOG_COND(state.isDebug, "t2fixup", "%s (%s) -> returning %s",
			            oidp == hwProductOid ? "hw.product" : "hw.model", procName, reply);
			return SYSCTL_OUT(req, reply, strlen(reply) + 1);
		}
	} else if (isHwTargetSysctlCaller(pid, procName)) {
		const char *reply = state.activeBridgeModel;
		SYSLOG_COND(state.isDebug, "t2fixup", "hw.target (%s, pid=%d) -> returning %s",
		            procName[0] != '\0' ? procName : "unknown", pid, reply);
		return SYSCTL_OUT(req, reply, strlen(reply) + 1);
	}

	return fallback ? fallback(oidp, arg1, arg2, req) : EINVAL;
}

int sysctlHwModel(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
	return respondInstallerSysctlString(oidp, arg1, arg2, req, orgHwModelHandler);
}

int sysctlHwProduct(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
	return respondInstallerSysctlString(oidp, arg1, arg2, req, orgHwProductHandler);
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

template <typename T>
LIBKERN_RETURNS_NOT_RETAINED T *publishCachedObject(T **slot, LIBKERN_CONSUMED T *fresh) {
	if (!fresh)
		return nullptr;
	T *expected = nullptr;
	if (__atomic_compare_exchange_n(slot, &expected, fresh, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
#ifdef __clang_analyzer__
		// Clang's RetainCount checker does not model __atomic_compare_exchange_n escaping fresh into *slot.
		*slot = fresh;
#endif
		return fresh;
	}
	fresh->release();
	return expected;
}

LIBKERN_RETURNS_NOT_RETAINED OSData *getCachedSpoofApBoardData(uint32_t targetBoardId, unsigned int outLen,
                                                               bool useLegacyBank) {
	size_t idx = 0;
	if (outLen >= 1 && outLen <= sizeof(uint32_t))
		idx = outLen - 1;
	else if (outLen == sizeof(uint64_t))
		idx = 4;
	else
		return nullptr;

	size_t bank = useLegacyBank ? 1U : 0U;
	if (OSData *cached = __atomic_load_n(&sSpoofApBoardData[bank][idx], __ATOMIC_ACQUIRE))
		return cached;

	uint64_t leVal = targetBoardId;
	return publishCachedObject(&sSpoofApBoardData[bank][idx], OSData::withBytes(&leVal, outLen));
}

LIBKERN_RETURNS_NOT_RETAINED OSObject *getCachedSpoofModel(bool uppercase, bool isData, bool hadTrailingNul) {
	size_t caseIdx = uppercase ? 1U : 0U;
	if (isData) {
		size_t nulIdx = hadTrailingNul ? 1U : 0U;
		if (OSData *cached = __atomic_load_n(&sSpoofModelData[caseIdx][nulIdx], __ATOMIC_ACQUIRE))
			return cached;
	} else {
		if (OSString *cached = __atomic_load_n(&sSpoofModelString[caseIdx], __ATOMIC_ACQUIRE))
			return cached;
	}

	char modelBuf[sizeof(state.activeBridgeModel)] {};
	size_t len = strlcpy(modelBuf, state.activeBridgeModel, sizeof(modelBuf));
	if (len >= sizeof(modelBuf))
		len = sizeof(modelBuf) - 1;
	if (uppercase) {
		for (size_t i = 0; i < len; ++i) {
			if (modelBuf[i] >= 'a' && modelBuf[i] <= 'z')
				modelBuf[i] = static_cast<char>(modelBuf[i] - ('a' - 'A'));
		}
	}

	if (isData) {
		size_t nulIdx = hadTrailingNul ? 1U : 0U;
		unsigned int outLen = static_cast<unsigned int>(len + (hadTrailingNul ? 1U : 0U));
		return publishCachedObject(&sSpoofModelData[caseIdx][nulIdx], OSData::withBytes(modelBuf, outLen));
	}

	return publishCachedObject(&sSpoofModelString[caseIdx], OSString::withCString(modelBuf));
}

LIBKERN_RETURNS_NOT_RETAINED const OSSymbol *getSecureBootPolicyKey() {
	if (const OSSymbol *cached = __atomic_load_n(&sSecureBootPolicyKey, __ATOMIC_ACQUIRE))
		return cached;
	return publishCachedObject(
		&sSecureBootPolicyKey,
		OSSymbol::withCStringNoCopy("94B73556-2197-4702-82A8-3E1337DAFBFB:AppleSecureBootPolicy"));
}

bool publishSecureBootPolicyDecision(int32_t decision) {
	int32_t expected = kPolicyGateUnknown;
	return __atomic_compare_exchange_n(&sSecureBootPolicyGate, &expected, decision,
	                                   false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE);
}

// AppleImage4 only enables __img4_chip_ap_hybrid_relaxed (__property_relax_BORD ->
// __chip_cryptex1_boot_x86_void) when AppleSecureBootPolicy == 0x00 (No Security).
// Always fail closed if AppleSecureBootPolicy is absent or not 0x00, even under
// -t2tahoeforce, so Medium/Full Security never receives a mismatched ApBoardID.
// Avoid latching kPolicyGateBlocked on a null lookup so an early-boot read before
// NVRAM populates AppleSecureBootPolicy cannot permanently disable spoofing.
bool evaluateSecureBootPolicyObject(LIBKERN_CONSUMED OSObject *policyObj) {
	if (!policyObj) {
		bool expected = false;
		if (__atomic_compare_exchange_n(&sLoggedPolicyAbsent, &expected, true,
		                                false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
			SYSLOG("t2fixup", "AppleSecureBootPolicy absent; failing closed until readable");
		}
		return false;
	}

	uint32_t policy = UINT32_MAX;
	bool parsed = false;
	if (auto *policyData = OSDynamicCast(OSData, policyObj)) {
		unsigned int len = policyData->getLength();
		if (len >= 1 && len <= sizeof(uint32_t)) {
			policy = 0;
			memcpy(&policy, policyData->getBytesNoCopy(), len);
			parsed = true;
		}
	}
	policyObj->release();

	if (parsed && policy == 0U) {
		if (publishSecureBootPolicyDecision(kPolicyGateAllowed))
			SYSLOG("t2fixup", "AppleSecureBootPolicy=0x00 (No Security); NVRAM identity spoof active");
		return __atomic_load_n(&sSecureBootPolicyGate, __ATOMIC_ACQUIRE) == kPolicyGateAllowed;
	}

	if (publishSecureBootPolicyDecision(kPolicyGateBlocked)) {
		SYSLOG("t2fixup", "AppleSecureBootPolicy=0x%x (requires No Security 0x00); NVRAM identity spoof disabled",
		       policy);
	}
	return __atomic_load_n(&sSecureBootPolicyGate, __ATOMIC_ACQUIRE) == kPolicyGateAllowed;
}

bool isEfiSecureBootPolicySafe(const void *self) {
	int32_t gate = __atomic_load_n(&sSecureBootPolicyGate, __ATOMIC_ACQUIRE);
	if (gate != kPolicyGateUnknown)
		return gate == kPolicyGateAllowed;

	const OSSymbol *policyKey = getSecureBootPolicyKey();
	if (!policyKey || !orgEfiNvramCopyProperty)
		return false;
	return evaluateSecureBootPolicyObject(orgEfiNvramCopyProperty(self, policyKey, true));
}

bool isDtSecureBootPolicySafe(const void *self) {
	int32_t gate = __atomic_load_n(&sSecureBootPolicyGate, __ATOMIC_ACQUIRE);
	if (gate != kPolicyGateUnknown)
		return gate == kPolicyGateAllowed;

	if (!orgCopyPropertyWithGUIDAndName)
		return false;
	return evaluateSecureBootPolicyObject(
		orgCopyPropertyWithGUIDAndName(self, kAppleSecureBootGuid, "AppleSecureBootPolicy"));
}

bool isCurrentThreadInImg4Cryptex();
bool isCurrentThreadImg4LegacyFallback();

LIBKERN_RETURNS_RETAINED OSObject *spoofApBoardIdObject(LIBKERN_CONSUMED OSObject *orig, const char *procName, const char *sourceTag) {
	if (!orig)
		return nullptr;

	auto *origData = OSDynamicCast(OSData, orig);
	if (!origData)
		return orig;

	unsigned int origLen = origData->getLength();
	if (origLen == 0 || (origLen > sizeof(uint32_t) && origLen != sizeof(uint64_t)))
		return orig;

	uint64_t realBoardId = 0;
	memcpy(&realBoardId, origData->getBytesNoCopy(), origLen);

	if (!state.isForced && (realBoardId > UINT32_MAX || !isDroppedApBoardId(static_cast<uint32_t>(realBoardId))))
		return orig;

	uint32_t targetBoardId = resolveTargetApBoardId(state.activeBridgeModel);
	const char *targetBridge = state.activeBridgeModel;
	bool useLegacyBank = false;
	if (isCurrentThreadInImg4Cryptex() && isCurrentThreadImg4LegacyFallback() &&
	    targetBoardId != kDefaultTargetApBoardId) {
		targetBoardId = kDefaultTargetApBoardId;
		targetBridge = kDefaultBridgeModel;
		useLegacyBank = true;
	}
	if (realBoardId == targetBoardId)
		return orig;

	unsigned int outLen = origLen;
	if (outLen < sizeof(uint32_t) && (targetBoardId >> (outLen * 8)) != 0)
		outLen = sizeof(uint32_t);

	OSData *cached = getCachedSpoofApBoardData(targetBoardId, outLen, useLegacyBank);
	if (!cached)
		return orig;

	SYSLOG("t2fixup", "%s ApBoardID (%s): 0x%02llx -> 0x%02x (%s, %u bytes)",
	       sourceTag, procName, static_cast<unsigned long long>(realBoardId),
	       targetBoardId, targetBridge, outLen);
	cached->retain();
	orig->release();
	return cached;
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

LIBKERN_RETURNS_RETAINED OSObject *spoofHardwareModelObject(LIBKERN_CONSUMED OSObject *orig, const char *procName, const char *sourceTag,
                                                            const char *varTag, bool uppercase) {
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

	OSObject *cached = getCachedSpoofModel(uppercase, isData, hadTrailingNul);
	if (!cached)
		return orig;

	SYSLOG("t2fixup", "%s %s (%s): %.*s -> %s",
	       sourceTag, varTag, procName, static_cast<int>(realLen), realStr, state.activeBridgeModel);
	cached->retain();
	orig->release();
	return cached;
}

int enterImg4CryptexThread() {
	thread_t self = current_thread();
	if (!self)
		return -1;
	for (size_t i = 0; i < kImg4ThreadSlots; ++i) {
		thread_t expected = nullptr;
		if (__atomic_compare_exchange_n(&sImg4CryptexThreads[i], &expected, self,
		                                false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

void leaveImg4CryptexThread(int slot) {
	if (slot >= 0 && static_cast<size_t>(slot) < kImg4ThreadSlots)
		__atomic_store_n(&sImg4CryptexThreads[slot], nullptr, __ATOMIC_RELEASE);
}

bool isCurrentThreadInImg4Cryptex() {
	thread_t self = current_thread();
	if (!self)
		return false;
	for (size_t i = 0; i < kImg4ThreadSlots; ++i) {
		if (__atomic_load_n(&sImg4CryptexThreads[i], __ATOMIC_ACQUIRE) == self)
			return true;
	}
	return false;
}

bool isCurrentThreadImg4LegacyFallback() {
	thread_t self = current_thread();
	if (!self)
		return false;
	for (size_t i = 0; i < kImg4ThreadSlots; ++i) {
		if (__atomic_load_n(&sImg4LegacyFallbackThreads[i], __ATOMIC_ACQUIRE) == self)
			return true;
	}
	return false;
}

bool shouldSpoofNvramVar(const char *procName, SecureBootNvramVar var) {
	if (isApBoardIdSpoofProcess(procName))
		return true;
	// Scope non-installer callers (e.g. launchd/libignition grafting down-level
	// Safari Cryptexes) strictly to synchronous AppleImage4 BORD validation.
	return var == SecureBootNvramVar::ApBoardID && isCurrentThreadInImg4Cryptex();
}

void hookImg4FirmwareExecute(void *fw, const void *chip, const void *nonce) {
	if (!orgImg4FirmwareExecute)
		return;

	if (!state.isDormant && !state.isNativeSupported && !state.noApBoardFix && chip != nullptr) {
		const void *bootChip = __atomic_load_n(&sChipCryptex1BootX86, __ATOMIC_ACQUIRE);
		const void *genericChip = __atomic_load_n(&sChipCryptex1GenericX86, __ATOMIC_ACQUIRE);
		if ((bootChip && chip == bootChip) || (genericChip && chip == genericChip)) {
			int slot = enterImg4CryptexThread();
			orgImg4FirmwareExecute(fw, chip, nonce);
			leaveImg4CryptexThread(slot);
			return;
		}
	}

	orgImg4FirmwareExecute(fw, chip, nonce);
}

__attribute__((noinline)) LIBKERN_RETURNS_RETAINED OSObject *copySpoofedDtNvramVar(const void *self, const uint8_t *guid,
                                                                                   const char *name, SecureBootNvramVar var) {
	char procName[64] {};
	proc_selfname(procName, sizeof(procName));
	procName[sizeof(procName) - 1] = '\0';
	if (!shouldSpoofNvramVar(procName, var) || !isDtSecureBootPolicySafe(self))
		return orgCopyPropertyWithGUIDAndName(self, guid, name);

	OSObject *orig = orgCopyPropertyWithGUIDAndName(self, guid, name);
	if (var == SecureBootNvramVar::ApBoardID)
		return spoofApBoardIdObject(orig, procName, "IODTNVRAM");
	if (var == SecureBootNvramVar::BridgeOSHardwareModel)
		return spoofHardwareModelObject(orig, procName, "IODTNVRAM", "BridgeOSHardwareModel", true);
	return spoofHardwareModelObject(orig, procName, "IODTNVRAM", "HardwareModel", false);
}

LIBKERN_RETURNS_RETAINED OSObject *hookCopyPropertyWithGUIDAndName(const void *self, const uint8_t *guid, const char *name) {
	if (!orgCopyPropertyWithGUIDAndName)
		return nullptr;

	if (state.isDormant || state.isNativeSupported || state.noApBoardFix || !guid || !name)
		return orgCopyPropertyWithGUIDAndName(self, guid, name);

	if (memcmp(guid, kAppleSecureBootGuid, sizeof(kAppleSecureBootGuid)) == 0) {
		if (strcmp(name, "ApBoardID") == 0)
			return copySpoofedDtNvramVar(self, guid, name, SecureBootNvramVar::ApBoardID);
		if (strcmp(name, "HardwareModel") == 0)
			return copySpoofedDtNvramVar(self, guid, name, SecureBootNvramVar::HardwareModel);
	} else if (memcmp(guid, kAppleVendorGuid, sizeof(kAppleVendorGuid)) == 0) {
		if (strcmp(name, "BridgeOSHardwareModel") == 0)
			return copySpoofedDtNvramVar(self, guid, name, SecureBootNvramVar::BridgeOSHardwareModel);
	}

	return orgCopyPropertyWithGUIDAndName(self, guid, name);
}

__attribute__((noinline)) LIBKERN_RETURNS_RETAINED OSObject *copySpoofedEfiNvramVar(const void *self, const OSSymbol *aKey,
                                                                                    bool bypassPermission, SecureBootNvramVar var) {
	char procName[64] {};
	proc_selfname(procName, sizeof(procName));
	procName[sizeof(procName) - 1] = '\0';
	if (!shouldSpoofNvramVar(procName, var) || !isEfiSecureBootPolicySafe(self))
		return orgEfiNvramCopyProperty(self, aKey, bypassPermission);

	OSObject *orig = orgEfiNvramCopyProperty(self, aKey, bypassPermission);
	if (var == SecureBootNvramVar::ApBoardID)
		return spoofApBoardIdObject(orig, procName, "AppleEFINVRAM");
	if (var == SecureBootNvramVar::BridgeOSHardwareModel)
		return spoofHardwareModelObject(orig, procName, "AppleEFINVRAM", "BridgeOSHardwareModel", true);
	return spoofHardwareModelObject(orig, procName, "AppleEFINVRAM", "HardwareModel", false);
}

LIBKERN_RETURNS_RETAINED OSObject *hookEfiNvramCopyProperty(const void *self, const OSSymbol *aKey, bool bypassPermission) {
	if (!orgEfiNvramCopyProperty)
		return nullptr;

	if (state.isDormant || state.isNativeSupported || state.noApBoardFix || !aKey)
		return orgEfiNvramCopyProperty(self, aKey, bypassPermission);

	SecureBootNvramVar var = classifySecureBootNvramKey(aKey->getCStringNoCopy());
	if (var == SecureBootNvramVar::None)
		return orgEfiNvramCopyProperty(self, aKey, bypassPermission);

	return copySpoofedEfiNvramVar(self, aKey, bypassPermission, var);
}

} // namespace

void injectDeviceTreeProperties() {
	if (state.isDormant || !gIODTPlane)
		return;

	if (!state.spoofBridgeModel && !state.spoofBoardId) {
		SYSLOG("t2fixup", "Preserving native IODeviceTree bridge-model and board-id (opt in via -t2spoofbridge / -t2spoofboard)");
		return;
	}

	OSData *bridgeData = state.spoofBridgeModel
	                         ? OSData::withBytes(state.activeBridgeModel,
	                                             static_cast<unsigned int>(strlen(state.activeBridgeModel) + 1))
	                         : nullptr;
	OSData *boardData = state.spoofBoardId
	                        ? OSData::withBytes(state.activeBoardId,
	                                            static_cast<unsigned int>(strlen(state.activeBoardId) + 1))
	                        : nullptr;
	if ((state.spoofBridgeModel && !bridgeData) || (state.spoofBoardId && !boardData)) {
		SYSLOG("t2fixup", "Failed to allocate OSData for DeviceTree injection");
		if (bridgeData) bridgeData->release();
		if (boardData) boardData->release();
		return;
	}

	unsigned int boardSwaps = 0;
	unsigned int bridgeSwaps = 0;

	if (IORegistryEntry *root = IORegistryEntry::getRegistryRoot()) {
		if (bridgeData) {
			if (root->setProperty("bridge-model", bridgeData))
				++bridgeSwaps;
			if (root->setProperty("BridgeOSHardwareModel", bridgeData))
				++bridgeSwaps;
		}
		if (boardData && root->setProperty("board-id", boardData))
			++boardSwaps;
	}

	updateRegistryPath("/", bridgeData, boardData, boardSwaps, bridgeSwaps);
	updateRegistryPath("/chosen", bridgeData, boardData, boardSwaps, bridgeSwaps);
	updateRegistryPath("/efi/platform", bridgeData, boardData, boardSwaps, bridgeSwaps);

	// Never write to IODeviceTree:/options (AppleEFINVRAM): setProperty() persists
	// unqualified keys under 7C436110-... into T2 NVRAM flash. Keep options only to
	// exclude it from the recursive in-memory DeviceTree walk below.
	IORegistryEntry *options = IORegistryEntry::fromPath("/options", gIODTPlane);

	if (IORegistryIterator *iter = IORegistryIterator::iterateOver(gIODTPlane, kIORegistryIterateRecursively)) {
		while (IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, iter->getNextObject())) {
			if (entry == options)
				continue;

			bool hasBridgeModel = entry->getProperty("bridge-model") != nullptr;
			if (bridgeData) {
				if (hasBridgeModel) {
					if (entry->setProperty("bridge-model", bridgeData))
						++bridgeSwaps;
					if (entry->setProperty("BridgeOSHardwareModel", bridgeData))
						++bridgeSwaps;
				} else if (entry->getProperty("BridgeOSHardwareModel") != nullptr) {
					if (entry->setProperty("BridgeOSHardwareModel", bridgeData))
						++bridgeSwaps;
				}
			}
			if (entry->getProperty("board-id") != nullptr) {
				if (boardData && entry->setProperty("board-id", boardData))
					++boardSwaps;
				if (bridgeData && !hasBridgeModel && entry->setProperty("bridge-model", bridgeData))
					++bridgeSwaps;
			}
		}
		iter->release();
	}

	if (options)
		options->release();

	SYSLOG("t2fixup", "DeviceTree updated: boardSwap=%u bridgeSwap=%u (board=%s, bridge=%s)",
	       boardSwaps, bridgeSwaps, state.activeBoardId, state.activeBridgeModel);

	if (bridgeData) bridgeData->release();
	if (boardData) boardData->release();
}

void injectIOServiceProperties() {
	if (state.isDormant || !gIOServicePlane)
		return;

	if (!state.spoofBridgeModel && !state.spoofBoardId) {
		SYSLOG_COND(state.isDebug, "t2fixup", "Preserving native IOService bridge-model and board-id");
		return;
	}

	unsigned int updated = 0;
	if (IORegistryIterator *iter = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
		while (IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, iter->getNextObject())) {
			const OSMetaClass *meta = entry->getMetaClass();
			const char *className = meta ? meta->getClassName() : nullptr;
			const char *entryName = entry->getName();

			// Never call setProperty() on NVRAM nodes in IOService plane either.
			if ((className && (strcmp(className, "AppleEFINVRAM") == 0 || strcmp(className, "IODTNVRAM") == 0)) ||
			    (entryName && strcmp(entryName, "options") == 0)) {
				continue;
			}

			bool hasBridgeProp = state.spoofBridgeModel &&
			                     (entry->getProperty("bridge-model") != nullptr ||
			                      entry->getProperty("BridgeOSHardwareModel") != nullptr ||
			                      entry->getProperty("target-type") != nullptr);
			bool hasBoardProp = state.spoofBoardId && entry->getProperty("board-id") != nullptr;
			bool isTargetService = state.spoofBridgeModel &&
			                       (isTargetServiceName(className, true) || isTargetServiceName(entryName, false));

			if (hasBridgeProp || hasBoardProp || isTargetService) {
				applyIOServiceProperties(entry);
				++updated;
			}
		}
		iter->release();
	}

	SYSLOG("t2fixup", "IOService plane updated: %u services configured (bridge=%s, board=%s)",
	       updated, state.activeBridgeModel, state.activeBoardId);

	if (state.spoofBridgeModel) {
		notifyHost = registerPublishMatch("AppleEmbeddedOSSupportHost");
		notifyACM = registerPublishMatch("AppleCredentialManager");
	}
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
	hwProductOid = findSysctlOid(patcher, "hw", "product");
	hwTargetOid = findSysctlOid(patcher, "hw", "target");

	t_sysctlHandler modelHandler = hwModelOid ? hwModelOid->oid_handler : nullptr;
	t_sysctlHandler productHandler = hwProductOid ? hwProductOid->oid_handler : nullptr;
	t_sysctlHandler targetHandler = hwTargetOid ? hwTargetOid->oid_handler : nullptr;

	if (!modelHandler && !productHandler && !targetHandler) {
		SYSLOG("t2fixup", "hw.model/hw.product/hw.target OIDs unavailable; skipping model spoof");
		return true;
	}

	// Route each distinct kernel handler at most once; on XNU, hw.model, hw.product,
	// and hw.target all share sysctl_hw_generic.
	bool modelActive = false;
	if (modelHandler) {
		orgHwModelHandler = routeSysctlHandler(patcher, modelHandler, sysctlHwModel);
		modelActive = (orgHwModelHandler != nullptr);
		if (!modelActive)
			SYSLOG("t2fixup", "Failed to hook hw.model sysctl handler");
	}

	bool productActive = false;
	if (productHandler) {
		if (productHandler == modelHandler) {
			productActive = modelActive;
		} else {
			orgHwProductHandler = routeSysctlHandler(patcher, productHandler, sysctlHwProduct);
			productActive = (orgHwProductHandler != nullptr);
			if (!productActive)
				SYSLOG("t2fixup", "Failed to hook hw.product sysctl handler");
		}
	}

	bool targetActive = false;
	if (targetHandler) {
		if (targetHandler == modelHandler) {
			targetActive = modelActive;
		} else if (targetHandler == productHandler) {
			targetActive = productActive;
		} else {
			orgHwTargetHandler = routeSysctlHandler(patcher, targetHandler, sysctlHwTarget);
			targetActive = (orgHwTargetHandler != nullptr);
			if (!targetActive)
				SYSLOG("t2fixup", "Failed to hook hw.target sysctl handler");
		}
	}

	SYSLOG("t2fixup", "Hooked sysctl handlers (hw.model=%s, hw.product=%s, hw.target=%s)",
	       modelActive ? "active" : "inactive",
	       productActive ? "active" : "inactive",
	       targetActive ? "active" : "inactive");
	return true;
}

void hookEfiNvramSymbols(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (state.noApBoardFix || state.isNativeSupported || state.isDormant || orgEfiNvramCopyProperty)
		return;

	KernelPatcher::RouteRequest req(
		"__ZNK13AppleEFINVRAM12copyPropertyEPK8OSSymbolb",
		hookEfiNvramCopyProperty,
		orgEfiNvramCopyProperty);
	if (patcher.routeMultiple(index, &req, 1, address, size)) {
		SYSLOG("t2fixup", "Hooked AppleEFINVRAM::copyProperty (id=%zu, target ApBoardID=0x%02x, HardwareModel=%s)",
		       index, resolveTargetApBoardId(state.activeBridgeModel), state.activeBridgeModel);
	} else {
		auto err = patcher.getError();
		if (index != KernelPatcher::KernelID) {
			SYSLOG("t2fixup", "Failed to hook AppleEFINVRAM::copyProperty in kext (%d)", err);
		}
		patcher.clearError();
		orgEfiNvramCopyProperty = nullptr;
	}
}

void hookImage4Symbols(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (state.noApBoardFix || state.isNativeSupported || state.isDormant || orgImg4FirmwareExecute)
		return;

	mach_vm_address_t bootChip = patcher.solveSymbol(index, "__img4_chip_cryptex1_boot_x86");
	if (!bootChip)
		patcher.clearError();
	mach_vm_address_t genericChip = patcher.solveSymbol(index, "__img4_chip_cryptex1_generic_x86");
	if (!genericChip)
		patcher.clearError();

	if (!bootChip && !genericChip)
		return;

	__atomic_store_n(&sChipCryptex1BootX86, reinterpret_cast<const void *>(bootChip), __ATOMIC_RELEASE);
	__atomic_store_n(&sChipCryptex1GenericX86, reinterpret_cast<const void *>(genericChip), __ATOMIC_RELEASE);

	KernelPatcher::RouteRequest req(
		"_img4_firmware_execute",
		hookImg4FirmwareExecute,
		orgImg4FirmwareExecute);
	if (patcher.routeMultiple(index, &req, 1, address, size)) {
		SYSLOG("t2fixup", "Hooked AppleImage4::_img4_firmware_execute (id=%zu, bootChip=%d, genericChip=%d)",
		       index, bootChip != 0 ? 1 : 0, genericChip != 0 ? 1 : 0);
	} else {
		auto err = patcher.getError();
		if (index != KernelPatcher::KernelID) {
			SYSLOG("t2fixup", "Failed to hook AppleImage4::_img4_firmware_execute in kext (%d)", err);
		}
		patcher.clearError();
		orgImg4FirmwareExecute = nullptr;
		__atomic_store_n(&sChipCryptex1BootX86, nullptr, __ATOMIC_RELEASE);
		__atomic_store_n(&sChipCryptex1GenericX86, nullptr, __ATOMIC_RELEASE);
	}
}

void installNvramHooks(KernelPatcher &patcher) {
	if (state.noApBoardFix) {
		SYSLOG("t2fixup", "NVRAM ApBoardID override disabled via -t2noapboardfix");
		return;
	}

	// On Intel Macs, IODeviceTree:/options is AppleEFINVRAM (com.apple.driver.AppleEFINVRAM),
	// which overrides all copyProperty/getProperty variants and bypasses IODTNVRAM.
	hookEfiNvramSymbols(patcher, KernelPatcher::KernelID);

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

void setCurrentThreadImg4LegacyFallback(bool enabled) {
	thread_t self = current_thread();
	if (!self)
		return;

	if (proc_selfpid() == 1) {
		__atomic_store_n(&sImg4LegacyFallbackThreads[0], enabled ? self : nullptr, __ATOMIC_RELEASE);
		return;
	}

	if (!enabled) {
		for (size_t i = 1; i < kImg4ThreadSlots; ++i) {
			thread_t expected = self;
			__atomic_compare_exchange_n(&sImg4LegacyFallbackThreads[i], &expected, nullptr,
			                            false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		}
		return;
	}

	for (size_t i = 1; i < kImg4ThreadSlots; ++i) {
		if (__atomic_load_n(&sImg4LegacyFallbackThreads[i], __ATOMIC_ACQUIRE) == self)
			return;
	}
	for (size_t i = 1; i < kImg4ThreadSlots; ++i) {
		thread_t expected = nullptr;
		if (__atomic_compare_exchange_n(&sImg4LegacyFallbackThreads[i], &expected, self,
		                                false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			return;
		}
	}

	size_t victim = 1U + (__atomic_fetch_add(&sImg4LegacyFallbackEvict, 1U, __ATOMIC_RELAXED) %
	                      (kImg4ThreadSlots - 1U));
	__atomic_store_n(&sImg4LegacyFallbackThreads[victim], self, __ATOMIC_RELEASE);
}

} // namespace t2fixup
