#include "t2_config.hpp"
#include "t2_manifest.hpp"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" EXPORT const char *const kDroppedBoardIds[] = {
	"Mac-937A206F2EE63C01", // MacBookPro15,1
	"Mac-1E7E29AD0135F9BC", // MacBookPro15,3
	"Mac-827FB448E656EC26", // MacBookPro15,2
	"Mac-53FDB3D8DB8CA971", // MacBookPro15,4
	"Mac-E7203C0F68AA0004", // MacBookPro16,3
	"Mac-7BA5B2D9E42DDD94", // iMacPro1,1
	"Mac-827FAC58A8FDFA22", // MacBookAir8,1
	"Mac-226CB3C6A851A671", // MacBookAir8,2
	"Mac-0CFF9C7C2B63DF8D", // MacBookAir9,1
	"Mac-7BA5B2DFE22DDD8C", // Macmini8,1
	nullptr
};

extern "C" EXPORT const char *const kDroppedBoardModels[] = {
	"j680ap",
	"j137ap",
	"j140kap",
	"j140aap",
	"j132ap",
	"j174ap",
	"j780ap",
	"j213ap",
	"j223ap",
	"j230kap",
	nullptr
};

namespace t2fixup {

T2State state {
	"j214kap",              // activeBridgeModel
	"Mac-5F9802EFE386AA28", // activeBoardId
	"MacBookPro16,2",       // activeModel
	false,                  // isDebug
	false,                  // isForced
	false,                  // isDormant
	false,                  // isNativeSupported
	false,                  // isDroppedWifiModel
	true,                   // noAcmFix
	false,                  // noApBoardFix
	false,                  // noVfsFix
	false,                  // spoofBoardId
	false,                  // spoofBridgeModel
	false,                  // hasCustomBridgeArg
	false,                  // hasCustomBoardArg
	false                   // noBtCoexFix
};

namespace {

struct NativeTahoeModel {
	const char *model;
	const char *boardId;
};

constexpr NativeTahoeModel kNativeTahoeModels[] = {
	{ "MacBookPro16,1", "Mac-E1008331FDC96864" },
	{ "MacBookPro16,2", "Mac-5F9802EFE386AA28" },
	{ "MacBookPro16,4", "Mac-A61BADE1FDAD7B05" },
	{ "iMac20,1",       "Mac-CFF7D910A743CAAF" },
	{ "iMac20,2",       "Mac-AF89B6D9451A490B" },
	{ "MacPro7,1",      "Mac-27AD2F918AE68F61" },
};

bool hasBootFlag(const char *arg) {
	char dummy[8] {};
	return PE_parse_boot_argn(arg, dummy, sizeof(dummy));
}

bool iequalsN(const char *a, const char *b, size_t n) {
	for (size_t i = 0; i < n; ++i) {
		if (asciiLower(a[i]) != asciiLower(b[i]))
			return false;
	}
	return true;
}

void applyDetectedTargetProfile(const TargetIdentityProfile *profile) {
	if (!profile)
		return;

	if (!state.hasCustomBridgeArg && !state.hasCustomBoardArg) {
		strlcpy(state.activeBridgeModel, profile->bridgeModel, sizeof(state.activeBridgeModel));
		strlcpy(state.activeBoardId, profile->boardId, sizeof(state.activeBoardId));
		strlcpy(state.activeModel, profile->model, sizeof(state.activeModel));
		return;
	}

	// Preserve coherent sibling pairs derived from an explicit t2tahoe-bridge= or
	// t2tahoe-board= override; only fill fields that could not be resolved from it.
	if (state.hasCustomBridgeArg && !state.hasCustomBoardArg) {
		if (!resolveTargetProfileByBridgeModel(state.activeBridgeModel)) {
			strlcpy(state.activeBoardId, profile->boardId, sizeof(state.activeBoardId));
			strlcpy(state.activeModel, profile->model, sizeof(state.activeModel));
		}
		return;
	}

	if (!state.hasCustomBridgeArg && state.hasCustomBoardArg) {
		if (!resolveTargetProfileByBoardId(state.activeBoardId)) {
			strlcpy(state.activeBridgeModel, profile->bridgeModel, sizeof(state.activeBridgeModel));
			strlcpy(state.activeModel, profile->model, sizeof(state.activeModel));
		}
	}
}

void inspectT2FirmwareIdentity(bool &outDroppedT2, bool &outDroppedWifi,
                               const TargetIdentityProfile *&outProfile) {
	outDroppedT2 = false;
	outDroppedWifi = false;
	outProfile = nullptr;

	IORegistryEntry *options = IORegistryEntry::fromPath("/options", gIODTPlane);
	if (!options)
		return;

	if (OSObject *apBoardObj = options->copyProperty("94B73556-2197-4702-82A8-3E1337DAFBFB:ApBoardID")) {
		if (auto *apBoardData = OSDynamicCast(OSData, apBoardObj)) {
			unsigned int len = apBoardData->getLength();
			if (len > 0 && len <= sizeof(uint32_t)) {
				uint32_t boardId = 0;
				memcpy(&boardId, apBoardData->getBytesNoCopy(), len);
				if (isDroppedApBoardId(boardId)) {
					outDroppedT2 = true;
					outDroppedWifi = isDroppedWifiApBoardId(boardId);
					outProfile = resolveTargetProfileForDroppedApBoardId(boardId);
					SYSLOG("t2fixup", "Dropped T2 firmware ApBoardID 0x%02x detected%s; staying active",
					       boardId, outDroppedWifi ? " (dropped Wi-Fi model)" : "");
				}
			}
		}
		apBoardObj->release();
	}

	if (!outDroppedT2) {
		if (OSObject *hwModelObj = options->copyProperty("94B73556-2197-4702-82A8-3E1337DAFBFB:HardwareModel")) {
			const char *bytes = nullptr;
			size_t len = 0;
			if (auto *hwData = OSDynamicCast(OSData, hwModelObj)) {
				bytes = static_cast<const char *>(hwData->getBytesNoCopy());
				len = hwData->getLength();
			} else if (auto *hwStr = OSDynamicCast(OSString, hwModelObj)) {
				bytes = hwStr->getCStringNoCopy();
				len = hwStr->getLength();
			}
			if (bytes && len > 0 && isDroppedBridgeModel(bytes, len)) {
				outDroppedT2 = true;
				outDroppedWifi = isDroppedWifiBridgeModel(bytes, len);
				outProfile = resolveTargetProfileForDroppedBridgeModel(bytes, len);
				size_t printLen = len;
				while (printLen > 0 && bytes[printLen - 1] == '\0')
					--printLen;
				SYSLOG("t2fixup", "Dropped T2 firmware HardwareModel %.*s detected%s; staying active",
				       static_cast<int>(printLen), bytes, outDroppedWifi ? " (dropped Wi-Fi model)" : "");
			}
			hwModelObj->release();
		}
	}

	options->release();
}

} // namespace

void readBootArguments() {
	// Lilu's plugin_start.cpp invokes pluginStart() before parsing -liludbgall into
	// ADDPR(debugEnabled), so parse -liludbgall here directly as well.
	state.isDebug = ADDPR(debugEnabled) || hasBootFlag("-t2tahoefixupdbg") ||
	                hasBootFlag("-t2dbg") || hasBootFlag("-liludbgall");
	state.isForced = hasBootFlag("-t2tahoeforce");
	state.isDormant = hasBootFlag("-t2tahoedormant");
	// Keep real hardware SEP/ACM active by default; opt in to software fallback via -t2acmfallback.
	state.noAcmFix = !hasBootFlag("-t2acmfallback") || hasBootFlag("-t2noacmfix");
	state.noApBoardFix = hasBootFlag("-t2noapboardfix");
	state.noVfsFix = hasBootFlag("-t2novfs");
	state.spoofBoardId = hasBootFlag("-t2spoofboard");
	state.spoofBridgeModel = hasBootFlag("-t2spoofbridge");
	state.noBtCoexFix = hasBootFlag("-t2nobtcoexfix");
	state.hasCustomBridgeArg = false;
	state.hasCustomBoardArg = false;

	strlcpy(state.activeBridgeModel, kDefaultBridgeModel, sizeof(state.activeBridgeModel));
	strlcpy(state.activeBoardId, kDefaultBoardId, sizeof(state.activeBoardId));
	strlcpy(state.activeModel, kDefaultSpoofModel, sizeof(state.activeModel));

	char bridgeBuf[sizeof(state.activeBridgeModel)] {};
	if (PE_parse_boot_argn("t2tahoe-bridge", bridgeBuf, sizeof(bridgeBuf)) && bridgeBuf[0] != '\0') {
		state.hasCustomBridgeArg = true;
		strlcpy(state.activeBridgeModel, bridgeBuf, sizeof(state.activeBridgeModel));
		for (size_t i = 0; state.activeBridgeModel[i] != '\0'; ++i)
			state.activeBridgeModel[i] = asciiLower(state.activeBridgeModel[i]);
	}

	char boardBuf[sizeof(state.activeBoardId)] {};
	if (PE_parse_boot_argn("t2tahoe-board", boardBuf, sizeof(boardBuf)) && boardBuf[0] != '\0') {
		state.hasCustomBoardArg = true;
		strlcpy(state.activeBoardId, boardBuf, sizeof(state.activeBoardId));
	}

	if (state.hasCustomBridgeArg) {
		if (const TargetIdentityProfile *profile = resolveTargetProfileByBridgeModel(state.activeBridgeModel)) {
			strlcpy(state.activeModel, profile->model, sizeof(state.activeModel));
			if (!state.hasCustomBoardArg)
				strlcpy(state.activeBoardId, profile->boardId, sizeof(state.activeBoardId));
		} else if (state.hasCustomBoardArg) {
			if (const TargetIdentityProfile *boardProfile = resolveTargetProfileByBoardId(state.activeBoardId))
				strlcpy(state.activeModel, boardProfile->model, sizeof(state.activeModel));
		}
	} else if (state.hasCustomBoardArg) {
		if (const TargetIdentityProfile *profile = resolveTargetProfileByBoardId(state.activeBoardId)) {
			strlcpy(state.activeBridgeModel, profile->bridgeModel, sizeof(state.activeBridgeModel));
			strlcpy(state.activeModel, profile->model, sizeof(state.activeModel));
		}
	}

	if (state.isDormant)
		SYSLOG("t2fixup", "Dormancy forced via -t2tahoedormant boot-arg");
	else if (state.isForced)
		SYSLOG("t2fixup", "Active mode forced via -t2tahoeforce boot-arg");

	SYSLOG_COND(state.isDebug, "t2fixup",
	            "Configuration: Model=%s Bridge=%s Board=%s Forced=%d AcmFallback=%d SpoofBridge=%d SpoofBoardId=%d NoBtCoexFix=%d",
	            state.activeModel, state.activeBridgeModel, state.activeBoardId, state.isForced ? 1 : 0,
	            state.noAcmFix ? 0 : 1, state.spoofBridgeModel ? 1 : 0, state.spoofBoardId ? 1 : 0,
	            state.noBtCoexFix ? 1 : 0);
}

void checkNativeSupport() {
	state.isNativeSupported = false;
	state.isDroppedWifiModel = false;
	if (!gIODTPlane)
		return;

	// T2 firmware protects Apple Secure Boot NVRAM variables from OpenCore SetVariable
	// overrides, so check them first before trusting spoofable SMBIOS model/board-id.
	// Detect dropped-Wi-Fi models and matched sibling target before any -t2tahoeforce
	// return and before injectDeviceTreeProperties() runs.
	bool droppedT2 = false;
	bool droppedWifi = false;
	const TargetIdentityProfile *detectedProfile = nullptr;
	inspectT2FirmwareIdentity(droppedT2, droppedWifi, detectedProfile);
	if (droppedWifi)
		state.isDroppedWifiModel = true;
	if (detectedProfile)
		applyDetectedTargetProfile(detectedProfile);
	if (droppedT2)
		return;

	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	if (!root)
		return;

	auto *modelData = OSDynamicCast(OSData, root->getProperty("model"));
	auto *boardData = OSDynamicCast(OSData, root->getProperty("board-id"));

	const char *boardStr = "";
	size_t boardLen = 0;
	if (boardData && boardData->getLength() > 0) {
		boardStr = static_cast<const char *>(boardData->getBytesNoCopy());
		boardLen = strnlen(boardStr, boardData->getLength());
		if (const TargetIdentityProfile *boardProfile = resolveTargetProfileForDroppedBoardId(boardStr, boardLen))
			applyDetectedTargetProfile(boardProfile);
		if (isDroppedWifiBoardId(boardStr, boardLen)) {
			state.isDroppedWifiModel = true;
			SYSLOG("t2fixup", "Dropped Wi-Fi board-id %.*s detected",
			       static_cast<int>(boardLen), boardStr);
		}
	}

	if (state.isForced) {
		root->release();
		return;
	}

	if (modelData && modelData->getLength() > 0) {
		const char *modelStr = static_cast<const char *>(modelData->getBytesNoCopy());
		size_t modelLen = strnlen(modelStr, modelData->getLength());

		for (const auto &native : kNativeTahoeModels) {
			size_t nModelLen = strlen(native.model);
			size_t nBoardLen = strlen(native.boardId);
			if (modelLen == nModelLen && strncmp(modelStr, native.model, nModelLen) == 0 &&
			    boardLen == nBoardLen && strncmp(boardStr, native.boardId, nBoardLen) == 0) {
				state.isNativeSupported = true;
				state.isDormant = true;
				SYSLOG("t2fixup", "Genuine native Tahoe model %s (%s); staying dormant", native.model, native.boardId);
				root->release();
				return;
			}
		}

		for (const auto &native : kNativeTahoeModels) {
			size_t nModelLen = strlen(native.model);
			if (modelLen == nModelLen && strncmp(modelStr, native.model, nModelLen) == 0) {
				if (boardLen > 0) {
					SYSLOG("t2fixup", "Spoofed model %s detected on dropped board %.*s; T2TahoeFixup active",
					       native.model, static_cast<int>(boardLen), boardStr);
				} else {
					SYSLOG("t2fixup", "Spoofed model %s detected on dropped board unknown; T2TahoeFixup active",
					       native.model);
				}
				break;
			}
		}
	}

	root->release();
}

void logActiveTargetProfile() {
	SYSLOG("t2fixup", "Active target profile: Model=%s Bridge=%s Board=%s ApBoardID=0x%02x (SpoofBridge=%d SpoofBoard=%d)",
	       state.activeModel, state.activeBridgeModel, state.activeBoardId,
	       resolveTargetApBoardId(state.activeBridgeModel),
	       state.spoofBridgeModel ? 1 : 0, state.spoofBoardId ? 1 : 0);
}

bool isNativeTahoeBoardId(const char *boardId, size_t len) {
	if (!boardId)
		return false;
	for (const auto &native : kNativeTahoeModels) {
		if (strlen(native.boardId) == len && iequalsN(boardId, native.boardId, len))
			return true;
	}
	return false;
}

bool isInstallerProcess(const char *name) {
	return isInstallerSysctlProcess(name);
}

} // namespace t2fixup
