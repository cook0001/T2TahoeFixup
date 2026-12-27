#include "t2_manifest.hpp"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

void *hostAlloc(size_t size) {
	return malloc(size);
}

void hostFree(void *ptr, size_t) {
	free(ptr);
}

bool containsStr(const char *haystack, const char *needle) {
	return haystack && needle && strstr(haystack, needle) != nullptr;
}

void testNormalizeVfsPath() {
	char out[128] {};
	assert(t2fixup::normalizeVfsPath("/System/Volumes/Data//private/tmp///source//boot/BuildManifest.plist", out, sizeof(out)));
	assert(strcmp(out, "/System/Volumes/Data/private/tmp/source/boot/BuildManifest.plist") == 0);

	assert(t2fixup::normalizeVfsPath("/", out, sizeof(out)));
	assert(strcmp(out, "/") == 0);

	assert(t2fixup::normalizeVfsPath("///", out, sizeof(out)));
	assert(strcmp(out, "/") == 0);

	assert(t2fixup::normalizeVfsPath("/tmp/a/", out, sizeof(out)));
	assert(strcmp(out, "/tmp/a") == 0);

	char tiny[4] {};
	assert(!t2fixup::normalizeVfsPath("/tmp/longpath", tiny, sizeof(tiny)));
	assert(!t2fixup::normalizeVfsPath("", out, sizeof(out)));
	assert(!t2fixup::normalizeVfsPath(nullptr, out, sizeof(out)));

	assert(t2fixup::normalizedPathEquals("/a//b///c/", "/a/b/c"));
	assert(t2fixup::normalizedPathEquals("///", "/"));
	assert(t2fixup::normalizedPathEquals("/tmp/BuildManifest.plist", "/tmp//BuildManifest.plist/"));
	assert(!t2fixup::normalizedPathEquals("/a/b", "/a/c"));
	assert(!t2fixup::normalizedPathEquals("/a/b", "/a/b/c"));
	assert(!t2fixup::normalizedPathEquals("", "/"));
	assert(!t2fixup::normalizedPathEquals(nullptr, "/"));
}

void testRelativeAndShadowPaths() {
	char out[128] {};
	assert(t2fixup::joinRelativeVfsPath("/Volumes/Update/softwareupdate.304/source//boot/", "BuildManifest.plist", out, sizeof(out)));
	assert(strcmp(out, "/Volumes/Update/softwareupdate.304/source/boot/BuildManifest.plist") == 0);

	assert(t2fixup::joinRelativeVfsPath("/", "boot//BuildManifest.plist", out, sizeof(out)));
	assert(strcmp(out, "/boot/BuildManifest.plist") == 0);

	assert(t2fixup::joinRelativeVfsPath("/Volumes/Update", "source//boot/BuildManifest.plist/", out, sizeof(out)));
	assert(strcmp(out, "/Volumes/Update/source/boot/BuildManifest.plist") == 0);

	assert(!t2fixup::joinRelativeVfsPath("relative/base", "BuildManifest.plist", out, sizeof(out)));
	assert(!t2fixup::joinRelativeVfsPath("/Volumes/Update", "/absolute/BuildManifest.plist", out, sizeof(out)));
	assert(!t2fixup::joinRelativeVfsPath("/Volumes/Update", "", out, sizeof(out)));
	assert(!t2fixup::joinRelativeVfsPath(nullptr, "BuildManifest.plist", out, sizeof(out)));

	char tiny[16] {};
	assert(!t2fixup::joinRelativeVfsPath("/Volumes/Update", "BuildManifest.plist", tiny, sizeof(tiny)));

	assert(t2fixup::formatShadowManifestPath("/private/var/MobileSoftwareUpdate", 0, out, sizeof(out)));
	assert(strcmp(out, "/private/var/MobileSoftwareUpdate/BuildManifest_T2.plist") == 0);
	assert(t2fixup::isShadowManifestPath(out));

	assert(t2fixup::formatShadowManifestPath("/Volumes/Update/", 3, out, sizeof(out)));
	assert(strcmp(out, "/Volumes/Update/BuildManifest_T2_3.plist") == 0);
	assert(t2fixup::isShadowManifestPath(out));

	assert(t2fixup::formatShadowManifestPath("/private/tmp", 12, out, sizeof(out)));
	assert(strcmp(out, "/private/tmp/BuildManifest_T2_12.plist") == 0);
	assert(t2fixup::isShadowManifestPath(out));

	assert(t2fixup::isShadowManifestPath("//private/var/MobileSoftwareUpdate//BuildManifest_T2.plist"));
	assert(t2fixup::isShadowManifestPath("/var/MobileSoftwareUpdate/BuildManifest_T2_1.plist"));
	assert(t2fixup::isShadowManifestPath("/tmp/BuildManifest_T2.plist"));
	assert(!t2fixup::isShadowManifestPath("/Volumes/Update/softwareupdate.304/source/boot/BuildManifest.plist"));
	assert(!t2fixup::isShadowManifestPath(""));
	assert(!t2fixup::isShadowManifestPath(nullptr));

	assert(!t2fixup::formatShadowManifestPath("relative", 0, out, sizeof(out)));
	assert(!t2fixup::formatShadowManifestPath("/private/tmp", 0, tiny, sizeof(tiny)));

	// Verify every configured shadow directory formats cleanly and matches isShadowManifestPath.
	constexpr size_t kTestSlots[] = { 0, 7 };
	for (size_t d = 0; d < t2fixup::kShadowDirCount; ++d) {
		for (size_t slot : kTestSlots) {
			assert(t2fixup::formatShadowManifestPath(t2fixup::kShadowManifestDirs[d], slot, out, sizeof(out)));
			assert(t2fixup::isShadowManifestPath(out));
		}
	}
}

void testDroppedTableIntegrity() {
	// Verify all 10 dropped ApBoardIDs are unique and disjoint from native Tahoe T2 ApBoardIDs.
	constexpr uint64_t kNativeTahoeApBoardIds[] = { 0x0F, 0x1E, 0x22, 0x23, 0x38, 0x3A, 0x3E, 0xF0 };
	uint64_t seen[t2fixup::kDroppedIdentityCount] {};

	for (size_t i = 0; i < t2fixup::kDroppedIdentityCount; ++i) {
		const auto &id = t2fixup::kDroppedT2Identities[i];
		assert(id.bridgeModel && id.bridgeModel[0] != '\0');
		assert(id.apBoardId && strncmp(id.apBoardId, "0x", 2) == 0);
		assert(id.apTarget && id.apTarget[0] != '\0');
		assert(id.apTargetType && id.apTargetType[0] != '\0');

		char *endPtr = nullptr;
		unsigned long val = strtoul(id.apBoardId, &endPtr, 16);
		assert(endPtr && *endPtr == '\0' && val > 0 && val <= 0xFF);
		seen[i] = static_cast<uint64_t>(val);

		for (size_t j = 0; j < i; ++j)
			assert(seen[j] != seen[i]);
		for (uint64_t nativeId : kNativeTahoeApBoardIds)
			assert(seen[i] != nativeId);
	}
}

void testMultiVariantAndApBoardIdCloning() {
	// Includes an Apple Silicon dict using ApBoardID=0x0E (ChipID 0x8103) to verify
	// non-T2 identities do not falsely satisfy Macmini8,1 (ChipID 0x8012, BoardID 0x0E).
	const char *xml =
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<plist version=\"1.0\">\n"
		"<dict>\n"
		"\t<key>BuildIdentities</key>\n"
		"\t<array>\n"
		"\t\t<dict>\n"
		"\t\t\t<key>ApBoardID</key>\n"
		"\t\t\t<string>0x0E</string>\n"
		"\t\t\t<key>ApChipID</key>\n"
		"\t\t\t<string>0x8103</string>\n"
		"\t\t\t<key>Info</key>\n"
		"\t\t\t<dict>\n"
		"\t\t\t\t<key>DeviceClass</key>\n"
		"\t\t\t\t<string>j293ap</string>\n"
		"\t\t\t\t<key>Variant</key>\n"
		"\t\t\t\t<string>CustomerInstall</string>\n"
		"\t\t\t</dict>\n"
		"\t\t</dict>\n"
		"\t\t<dict>\n"
		"\t\t\t<key>Ap,Target</key>\n"
		"\t\t\t<string>J214kMacAP</string>\n"
		"\t\t\t<key>Ap,TargetType</key>\n"
		"\t\t\t<string>j214kmac</string>\n"
		"\t\t\t<key>ApBoardID</key>\n"
		"\t\t\t<string>0x3E</string>\n"
		"\t\t\t<key>ApChipID</key>\n"
		"\t\t\t<string>0x8012</string>\n"
		"\t\t\t<key>Info</key>\n"
		"\t\t\t<dict>\n"
		"\t\t\t\t<key>DeviceClass</key>\n"
		"\t\t\t\t<string>j214kap</string>\n"
		"\t\t\t\t<key>Variant</key>\n"
		"\t\t\t\t<string>CustomerInstall</string>\n"
		"\t\t\t</dict>\n"
		"\t\t</dict>\n"
		"\t\t<dict>\n"
		"\t\t\t<key>Ap,Target</key>\n"
		"\t\t\t<string>J214kMacAP</string>\n"
		"\t\t\t<key>Ap,TargetType</key>\n"
		"\t\t\t<string>j214kmac</string>\n"
		"\t\t\t<key>ApBoardID</key>\n"
		"\t\t\t<string>0x3E</string>\n"
		"\t\t\t<key>ApChipID</key>\n"
		"\t\t\t<string>0x8012</string>\n"
		"\t\t\t<key>Info</key>\n"
		"\t\t\t<dict>\n"
		"\t\t\t\t<key>DeviceClass</key>\n"
		"\t\t\t\t<string>j214kap</string>\n"
		"\t\t\t\t<key>Variant</key>\n"
		"\t\t\t\t<string>RecoveryBoot</string>\n"
		"\t\t\t</dict>\n"
		"\t\t</dict>\n"
		"\t</array>\n"
		"</dict>\n"
		"</plist>\n";

	char *outBuf = nullptr;
	size_t outLen = 0;
	size_t outAlloc = 0;
	size_t clonedCount = 0;

	auto res = t2fixup::cloneBuildManifest(xml, strlen(xml), "j214kap", "j214kap",
	                                       hostAlloc, hostFree,
	                                       &outBuf, &outLen, &outAlloc, &clonedCount);
	assert(res == t2fixup::CloneManifestResult::Patched);
	assert(outBuf != nullptr);
	assert(outLen == strlen(outBuf));
	assert(clonedCount == 20); // 2 variants x 10 dropped models

	// Verify all 10 dropped models' ApBoardID, DeviceClass, Ap,Target, Ap,TargetType appear.
	for (size_t i = 0; i < t2fixup::kDroppedIdentityCount; ++i) {
		const auto &id = t2fixup::kDroppedT2Identities[i];
		char tag[64] {};
		snprintf(tag, sizeof(tag), "<string>%s</string>", id.bridgeModel);
		assert(containsStr(outBuf, tag));
		snprintf(tag, sizeof(tag), "<string>%s</string>", id.apBoardId);
		assert(containsStr(outBuf, tag));
		snprintf(tag, sizeof(tag), "<string>%s</string>", id.apTarget);
		assert(containsStr(outBuf, tag));
		snprintf(tag, sizeof(tag), "<string>%s</string>", id.apTargetType);
		assert(containsStr(outBuf, tag));
	}

	// Idempotency: re-running on the patched output must report AlreadyCovered.
	char *outBuf2 = nullptr;
	size_t outLen2 = 0;
	size_t outAlloc2 = 0;
	size_t clonedCount2 = 0;
	auto res2 = t2fixup::cloneBuildManifest(outBuf, outLen, "j214kap", "j214kap",
	                                        hostAlloc, hostFree,
	                                        &outBuf2, &outLen2, &outAlloc2, &clonedCount2);
	assert(res2 == t2fixup::CloneManifestResult::AlreadyCovered);
	assert(outBuf2 == nullptr);
	assert(clonedCount2 == 0);

	hostFree(outBuf, outAlloc);
}

void testRecoverFrom1026MangledManifest() {
	// Simulates a manifest previously mangled by 1.0.26: j680ap and j174ap dicts exist,
	// but still have j214kap's ApBoardID=0x3E.
	const char *xml =
		"<plist><dict><key>BuildIdentities</key><array>\n"
		"<dict><key>ApBoardID</key><string>0x3E</string><key>ApChipID</key><string>0x8012</string>"
		"<key>Info</key><dict><key>DeviceClass</key><string>j214kap</string><key>Variant</key><string>CustomerInstall</string></dict></dict>\n"
		"<dict><key>ApBoardID</key><string>0x3E</string><key>ApChipID</key><string>0x8012</string>"
		"<key>Info</key><dict><key>DeviceClass</key><string>j680ap</string><key>Variant</key><string>CustomerInstall</string></dict></dict>\n"
		"<dict><key>ApBoardID</key><string>0x3E</string><key>ApChipID</key><string>0x8012</string>"
		"<key>Info</key><dict><key>DeviceClass</key><string>j174ap</string><key>Variant</key><string>CustomerInstall</string></dict></dict>\n"
		"</array></dict></plist>\n";

	char *outBuf = nullptr;
	size_t outLen = 0;
	size_t outAlloc = 0;
	size_t clonedCount = 0;
	auto res = t2fixup::cloneBuildManifest(xml, strlen(xml), "j214kap", "j214kap",
	                                       hostAlloc, hostFree,
	                                       &outBuf, &outLen, &outAlloc, &clonedCount);
	assert(res == t2fixup::CloneManifestResult::Patched);
	assert(clonedCount == 10);
	assert(containsStr(outBuf, "<string>0x0E</string>"));
	assert(containsStr(outBuf, "<string>0x0B</string>"));
	hostFree(outBuf, outAlloc);
}

void testPreferredOverrideAndFallback() {
	const char *xml =
		"<plist><dict><key>BuildIdentities</key><array>\n"
		"<dict><key>Ap,Target</key><string>J160MacAP</string><key>Ap,TargetType</key><string>j160mac</string>"
		"<key>ApBoardID</key><string>0x0F</string><key>ApChipID</key><string>0x8012</string>"
		"<key>Info</key><dict><key>DeviceClass</key><string>j160ap</string><key>Variant</key><string>CustomerInstall</string></dict></dict>\n"
		"</array></dict></plist>\n";

	char *outBuf = nullptr;
	size_t outLen = 0;
	size_t outAlloc = 0;
	size_t clonedCount = 0;

	// Fallback when preferred is missing
	auto res = t2fixup::cloneBuildManifest(xml, strlen(xml), "j999ap", "j160ap",
	                                       hostAlloc, hostFree,
	                                       &outBuf, &outLen, &outAlloc, &clonedCount);
	assert(res == t2fixup::CloneManifestResult::Patched);
	assert(clonedCount == 10);
	assert(containsStr(outBuf, "<key>ApBoardID</key><string>0x0E</string>"));
	assert(containsStr(outBuf, "<key>Ap,Target</key><string>J174MacAP</string>"));
	hostFree(outBuf, outAlloc);
}

void testMalformedInputs() {
	char *outBuf = nullptr;
	size_t outLen = 0;
	size_t outAlloc = 0;
	size_t clonedCount = 0;

	assert(t2fixup::cloneBuildManifest(nullptr, 0, "j214kap", "j214kap", hostAlloc, hostFree,
	                                   &outBuf, &outLen, &outAlloc, &clonedCount) == t2fixup::CloneManifestResult::Failed);

	const char *noIds = "<plist><dict><key>Other</key><array></array></dict></plist>";
	assert(t2fixup::cloneBuildManifest(noIds, strlen(noIds), "j214kap", "j214kap", hostAlloc, hostFree,
	                                   &outBuf, &outLen, &outAlloc, &clonedCount) == t2fixup::CloneManifestResult::Failed);

	const char *unclosed = "<plist><dict><key>BuildIdentities</key><array><dict>";
	assert(t2fixup::cloneBuildManifest(unclosed, strlen(unclosed), "j214kap", "j214kap", hostAlloc, hostFree,
	                                   &outBuf, &outLen, &outAlloc, &clonedCount) == t2fixup::CloneManifestResult::Failed);
}

void testApBoardIdPolicy() {
	// Target bridge model -> ApBoardID (verified against macOS 26.7.3 Preboot aptickets).
	assert(t2fixup::resolveTargetApBoardId("j152fap") == 0x3A);
	assert(t2fixup::resolveTargetApBoardId("j160ap") == 0x0F);
	assert(t2fixup::resolveTargetApBoardId("j185ap") == 0x22);
	assert(t2fixup::resolveTargetApBoardId("j185fap") == 0x23);
	assert(t2fixup::resolveTargetApBoardId("j214ap") == 0x1E);
	assert(t2fixup::resolveTargetApBoardId("j214kap") == 0x3E);
	assert(t2fixup::resolveTargetApBoardId("J214KAP") == 0x3E);
	assert(t2fixup::resolveTargetApBoardId("j215ap") == 0x38);
	assert(t2fixup::resolveTargetApBoardId("x86legacyap") == 0xF0);
	assert(t2fixup::resolveTargetApBoardId("unknown") == t2fixup::kDefaultTargetApBoardId);
	assert(t2fixup::resolveTargetApBoardId("") == t2fixup::kDefaultTargetApBoardId);
	assert(t2fixup::resolveTargetApBoardId(nullptr) == t2fixup::kDefaultTargetApBoardId);

	// All 10 dropped T2 ApBoardIDs must match, and all native Tahoe ApBoardIDs must not.
	constexpr uint32_t kDropped[] = { 0x07, 0x0A, 0x0B, 0x0C, 0x0E, 0x17, 0x18, 0x37, 0x3B, 0x3F };
	for (uint32_t id : kDropped)
		assert(t2fixup::isDroppedApBoardId(id));

	constexpr uint32_t kNative[] = { 0x00, 0x0F, 0x1E, 0x22, 0x23, 0x38, 0x3A, 0x3E, 0xF0, 0xFF };
	for (uint32_t id : kNative)
		assert(!t2fixup::isDroppedApBoardId(id));

	// All 10 dropped T2 bridge models must match (including case-insensitivity and trailing NULs).
	constexpr const char *kDroppedModels[] = {
		"j680ap", "j137ap", "j140kap", "j140aap", "j132ap",
		"j174ap", "j780ap", "j213ap", "j223ap", "j230kap",
	};
	for (const char *m : kDroppedModels) {
		assert(t2fixup::isDroppedBridgeModel(m, strlen(m)));
		assert(t2fixup::isDroppedBridgeModel(m, strlen(m) + 1)); // includes trailing NUL
	}
	assert(t2fixup::isDroppedBridgeModel("J174AP\0\0", 8));
	assert(t2fixup::isDroppedBridgeModel("J230KAP", 7));

	constexpr const char *kNativeModels[] = {
		"j152fap", "j160ap", "j185ap", "j185fap", "j214ap",
		"j214kap", "j215ap", "x86legacyap", "", "j174apx",
	};
	for (const char *m : kNativeModels)
		assert(!t2fixup::isDroppedBridgeModel(m, strlen(m)));
	assert(!t2fixup::isDroppedBridgeModel("\0\0", 2));
	assert(!t2fixup::isDroppedBridgeModel(nullptr, 0));

	// Positive MSU/Splat/Cryptex process matches (full, 32-char p_name, and safe 16-char p_comm).
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.MobileSoftwareUpdate.UpdateBrainService"));
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.MobileSoftwareUpdate.CleanupPreparePathService"));
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.MobileSoftwareUpdate.CryptegraftService"));
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.MobileSoftwareUpdate.U"));
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.MobileSoftwareUpdate.C"));
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.NRD.UpdateBrainService"));
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.NRD.Up"));
	assert(t2fixup::isApBoardIdSpoofProcess("com.apple.mobile.softwareupdated"));
	assert(t2fixup::isApBoardIdSpoofProcess("UpdateBrainService"));
	assert(t2fixup::isApBoardIdSpoofProcess("UpdateBrainServi"));
	assert(t2fixup::isApBoardIdSpoofProcess("CryptegraftService"));
	assert(t2fixup::isApBoardIdSpoofProcess("cryptegraft"));
	assert(t2fixup::isApBoardIdSpoofProcess("OSInstaller"));
	assert(t2fixup::isApBoardIdSpoofProcess("osinstallersetupd"));
	assert(t2fixup::isApBoardIdSpoofProcess("osinstallersetup"));
	assert(t2fixup::isApBoardIdSpoofProcess("installer"));
	assert(t2fixup::isApBoardIdSpoofProcess("Install macOS Tahoe"));
	assert(t2fixup::isApBoardIdSpoofProcess("Install macOS Ta"));
	assert(t2fixup::isApBoardIdSpoofProcess("macOS Update Assistant"));
	assert(t2fixup::isApBoardIdSpoofProcess("macOS Update Ass"));
	assert(t2fixup::isApBoardIdSpoofProcess("macOS-Updateassistent"));
	assert(t2fixup::isApBoardIdSpoofProcess("macOS-Updateassi"));
	assert(t2fixup::isApBoardIdSpoofProcess("softwareupdated"));
	assert(t2fixup::isApBoardIdSpoofProcess("bootinstalld"));
	assert(t2fixup::isApBoardIdSpoofProcess("CleanupPreparePathService"));
	assert(t2fixup::isApBoardIdSpoofProcess("ramrod"));
	assert(t2fixup::isApBoardIdSpoofProcess("cryptexd"));
	assert(t2fixup::isApBoardIdSpoofProcess("cryptexctl"));

	// Exclusions: boot daemons (launchd is handled only inside AppleImage4::_img4_firmware_execute),
	// firmware/bridgeOS updaters, kernel, installer diagnostics, research tools, and unrelated Mobile* daemons.
	assert(!t2fixup::isApBoardIdSpoofProcess("launchd"));
	assert(!t2fixup::isApBoardIdSpoofProcess("launchd_sim"));
	assert(!t2fixup::isApBoardIdSpoofProcess("com.apple.Mobile"));
	assert(!t2fixup::isApBoardIdSpoofProcess("com.apple.MobileAsset.DownloadService.Builtin"));
	assert(!t2fixup::isApBoardIdSpoofProcess("com.apple.MobileAsset.AssetServ"));
	assert(!t2fixup::isApBoardIdSpoofProcess("com.apple.MobileInstallationHelperService"));
	assert(!t2fixup::isApBoardIdSpoofProcess("cryptexctl.research"));
	assert(!t2fixup::isApBoardIdSpoofProcess("cryptexctl.resea"));
	assert(!t2fixup::isApBoardIdSpoofProcess("installer-core"));
	assert(!t2fixup::isApBoardIdSpoofProcess("installerauthagent"));
	assert(!t2fixup::isApBoardIdSpoofProcess("installerauthage"));
	assert(!t2fixup::isApBoardIdSpoofProcess("installerdiagd"));
	assert(!t2fixup::isApBoardIdSpoofProcess("installerdiagwatcher"));
	assert(!t2fixup::isApBoardIdSpoofProcess("installerdiagwat"));
	assert(!t2fixup::isApBoardIdSpoofProcess("Install macOSFake"));
	assert(!t2fixup::isApBoardIdSpoofProcess("bridgeosupdated"));
	assert(!t2fixup::isApBoardIdSpoofProcess("bridgeOSUpdate"));
	assert(!t2fixup::isApBoardIdSpoofProcess("FirmwareUpdateLauncher"));
	assert(!t2fixup::isApBoardIdSpoofProcess("efiupdater"));
	assert(!t2fixup::isApBoardIdSpoofProcess("remoted"));
	assert(!t2fixup::isApBoardIdSpoofProcess("eoshostd"));
	assert(!t2fixup::isApBoardIdSpoofProcess("kernel_task"));
	assert(!t2fixup::isApBoardIdSpoofProcess("nvram"));
	assert(!t2fixup::isApBoardIdSpoofProcess("ioreg"));
	assert(!t2fixup::isApBoardIdSpoofProcess("BridgePatcher"));
	assert(!t2fixup::isApBoardIdSpoofProcess("PatchCraft-Diagnostics"));
	assert(!t2fixup::isApBoardIdSpoofProcess(""));
	assert(!t2fixup::isApBoardIdSpoofProcess(nullptr));
}

void testBuildManifestProcessPolicy() {
	// Stage 2 MSU, installer, Cryptex, and personalization processes must be allowed.
	assert(t2fixup::isBuildManifestPatchProcess("com.apple.MobileSoftwareUpdate.UpdateBrainService"));
	assert(t2fixup::isBuildManifestPatchProcess("com.apple.MobileSoftwareUpdate.CleanupPreparePathService"));
	assert(t2fixup::isBuildManifestPatchProcess("com.apple.MobileSoftwareUpdate.CryptegraftService"));
	assert(t2fixup::isBuildManifestPatchProcess("com.apple.MobileSoftwareUpdate.U"));
	assert(t2fixup::isBuildManifestPatchProcess("com.apple.MobileSoftwareUpdate.C"));
	assert(t2fixup::isBuildManifestPatchProcess("com.apple.NRD.UpdateBrainService"));
	assert(t2fixup::isBuildManifestPatchProcess("UpdateBrainService"));
	assert(t2fixup::isBuildManifestPatchProcess("CryptegraftService"));
	assert(t2fixup::isBuildManifestPatchProcess("cryptegraft"));
	assert(t2fixup::isBuildManifestPatchProcess("OSInstaller"));
	assert(t2fixup::isBuildManifestPatchProcess("OSISetup"));
	assert(t2fixup::isBuildManifestPatchProcess("OSUpdateAssistant"));
	assert(t2fixup::isBuildManifestPatchProcess("osupdateassistd"));
	assert(t2fixup::isBuildManifestPatchProcess("macOS Update Assistant"));
	assert(t2fixup::isBuildManifestPatchProcess("macOS Update Ass"));
	assert(t2fixup::isBuildManifestPatchProcess("macOS-Updateassistent"));
	assert(t2fixup::isBuildManifestPatchProcess("bootinstalld"));
	assert(t2fixup::isBuildManifestPatchProcess("CleanupPreparePathService"));
	assert(t2fixup::isBuildManifestPatchProcess("ramrod"));
	assert(t2fixup::isBuildManifestPatchProcess("cryptexd"));
	assert(t2fixup::isBuildManifestPatchProcess("cryptexctl"));
	assert(t2fixup::isBuildManifestPatchProcess("system_installd"));
	assert(t2fixup::isBuildManifestPatchProcess("installd"));

	// Early-boot, UI, kernel, filesystem, Stage 1 unarchiver, and firmware updater exclusions.
	assert(!t2fixup::isBuildManifestPatchProcess("kernel_task"));
	assert(!t2fixup::isBuildManifestPatchProcess("launchd"));
	assert(!t2fixup::isBuildManifestPatchProcess("WindowServer"));
	assert(!t2fixup::isBuildManifestPatchProcess("Installer Progress"));
	assert(!t2fixup::isBuildManifestPatchProcess("Language Chooser"));
	assert(!t2fixup::isBuildManifestPatchProcess("diskarbitrationd"));
	assert(!t2fixup::isBuildManifestPatchProcess("diskmanagementd"));
	assert(!t2fixup::isBuildManifestPatchProcess("mount_apfs"));
	assert(!t2fixup::isBuildManifestPatchProcess("fseventsd"));
	assert(!t2fixup::isBuildManifestPatchProcess("mds"));
	assert(!t2fixup::isBuildManifestPatchProcess("osinstallersetupd"));
	assert(!t2fixup::isBuildManifestPatchProcess("InstallAssistant"));
	assert(!t2fixup::isBuildManifestPatchProcess("startosinstall"));
	assert(!t2fixup::isBuildManifestPatchProcess("installer"));
	assert(!t2fixup::isBuildManifestPatchProcess("installer-core"));
	assert(!t2fixup::isBuildManifestPatchProcess("installerauthagent"));
	assert(!t2fixup::isBuildManifestPatchProcess("installerdiagd"));
	assert(!t2fixup::isBuildManifestPatchProcess("installerdiagwatcher"));
	assert(!t2fixup::isBuildManifestPatchProcess("cryptexctl.research"));
	assert(!t2fixup::isBuildManifestPatchProcess("softwareupdated"));
	assert(!t2fixup::isBuildManifestPatchProcess("bsdtar"));
	assert(!t2fixup::isBuildManifestPatchProcess("ditto"));
	assert(!t2fixup::isBuildManifestPatchProcess("mobileassetd"));
	assert(!t2fixup::isBuildManifestPatchProcess("com.apple.Mobile"));
	assert(!t2fixup::isBuildManifestPatchProcess("com.apple.MobileAsset.DownloadService.Builtin"));
	assert(!t2fixup::isBuildManifestPatchProcess("com.apple.MobileAsset.AssetServ"));
	assert(!t2fixup::isBuildManifestPatchProcess("com.apple.MobileInstallationHelperService"));
	assert(!t2fixup::isBuildManifestPatchProcess("bridgeosupdated"));
	assert(!t2fixup::isBuildManifestPatchProcess("bridgeOSUpdate"));
	assert(!t2fixup::isBuildManifestPatchProcess("FirmwareUpdateLauncher"));
	assert(!t2fixup::isBuildManifestPatchProcess("efiupdater"));
	assert(!t2fixup::isBuildManifestPatchProcess(""));
	assert(!t2fixup::isBuildManifestPatchProcess(nullptr));
}

void testSecureBootNvramKeyClassification() {
	using t2fixup::SecureBootNvramVar;
	using t2fixup::classifySecureBootNvramKey;

	// Uppercase, lowercase, and mixed-case Apple Secure Boot GUIDs.
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:ApBoardID") == SecureBootNvramVar::ApBoardID);
	assert(classifySecureBootNvramKey("94b73556-2197-4702-82a8-3e1337dafbfb:ApBoardID") == SecureBootNvramVar::ApBoardID);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82a8-3E1337dafbfb:HardwareModel") == SecureBootNvramVar::HardwareModel);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:HardwareModel") == SecureBootNvramVar::HardwareModel);
	assert(classifySecureBootNvramKey("4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:BridgeOSHardwareModel") == SecureBootNvramVar::BridgeOSHardwareModel);
	assert(classifySecureBootNvramKey("4d1ede05-38c7-4a6a-9cc6-4bcca8b38c14:BridgeOSHardwareModel") == SecureBootNvramVar::BridgeOSHardwareModel);

	// Non-matching variables under the same GUIDs.
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:ApChipID") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:ApECID") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:AppleSecureBootPolicy") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:ApBoardID2") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:apboardid") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:BackgroundColor") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:bridgeoshardwaremodel") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ApBoardID") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB:BridgeOSHardwareModel") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("4D") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("4d1ede05-38c7-4a6a-9cc6-4bcca8b38c14") == SecureBootNvramVar::None);

	// Unrelated GUIDs, missing colon, truncated, empty, and null inputs.
	assert(classifySecureBootNvramKey("7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFA:ApBoardID") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB/ApBoardID") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94B73556-2197-4702-82A8-3E1337DAFBFB") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("94") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("9") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("ApBoardID") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey("") == SecureBootNvramVar::None);
	assert(classifySecureBootNvramKey(nullptr) == SecureBootNvramVar::None);
}

void testFileRoundTrip(const char *inPath, const char *outPath, bool expectAlreadyCovered) {
	FILE *f = fopen(inPath, "rb");
	assert(f != nullptr);
	assert(fseek(f, 0, SEEK_END) == 0);
	long sz = ftell(f);
	assert(sz > 0);
	assert(fseek(f, 0, SEEK_SET) == 0);

	char *src = static_cast<char *>(malloc(static_cast<size_t>(sz) + 1));
	assert(src != nullptr);
	assert(fread(src, 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz));
	fclose(f);
	src[sz] = '\0';

	char *outBuf = nullptr;
	size_t outLen = 0;
	size_t outAlloc = 0;
	size_t clonedCount = 0;
	auto res = t2fixup::cloneBuildManifest(src, static_cast<size_t>(sz), "j214kap", "j214kap",
	                                       hostAlloc, hostFree,
	                                       &outBuf, &outLen, &outAlloc, &clonedCount);
	free(src);

	if (expectAlreadyCovered) {
		assert(res == t2fixup::CloneManifestResult::AlreadyCovered);
		assert(outBuf == nullptr);
		printf("  [OK] %s -> AlreadyCovered (%ld bytes)\n", inPath, sz);
		return;
	}

	assert(res == t2fixup::CloneManifestResult::Patched);
	assert(outBuf != nullptr);
	assert(clonedCount == 30); // 3 variants x 10 dropped T2 models

	// Re-run on patched output to verify idempotency on real manifest.
	char *outBuf2 = nullptr;
	size_t outLen2 = 0;
	size_t outAlloc2 = 0;
	size_t clonedCount2 = 0;
	auto res2 = t2fixup::cloneBuildManifest(outBuf, outLen, "j214kap", "j214kap",
	                                        hostAlloc, hostFree,
	                                        &outBuf2, &outLen2, &outAlloc2, &clonedCount2);
	assert(res2 == t2fixup::CloneManifestResult::AlreadyCovered);
	assert(outBuf2 == nullptr);

	if (outPath) {
		FILE *of = fopen(outPath, "wb");
		assert(of != nullptr);
		assert(fwrite(outBuf, 1, outLen, of) == outLen);
		fclose(of);
	}

	printf("  [OK] %s -> Patched (%ld -> %zu bytes, cloned=%zu)\n", inPath, sz, outLen, clonedCount);
	hostFree(outBuf, outAlloc);
}

// Regression locks: these behaviors are already correct, but were not asserted.
// Pinning them keeps a future refactor from silently loosening the span/length
// matching or the output-buffer bounds.
void testSpanAndBufferBoundaries() {
	// resolveTargetApBoardId uses equal-length, case-insensitive span matching, so
	// neither a strict prefix nor a longer string may match a table entry.
	assert(t2fixup::resolveTargetApBoardId("j214") == t2fixup::kDefaultTargetApBoardId);
	assert(t2fixup::resolveTargetApBoardId("j214kapx") == t2fixup::kDefaultTargetApBoardId);
	// Case-insensitivity must hold for every entry, not only j214kap.
	assert(t2fixup::resolveTargetApBoardId("X86LEGACYAP") == 0xF0);

	// isDroppedBridgeModel honors the caller-supplied length independently of the
	// string's own terminator: a 4-char span of "j174ap" is not the model "j174ap".
	assert(!t2fixup::isDroppedBridgeModel("j174ap", 4));

	// classifySecureBootNvramKey compares the variable name with strcmp (exact),
	// so a strict prefix of a real variable name must not match.
	assert(t2fixup::classifySecureBootNvramKey(
	           "94B73556-2197-4702-82A8-3E1337DAFBFB:ApBoard") == t2fixup::SecureBootNvramVar::None);
	assert(t2fixup::classifySecureBootNvramKey(
	           "94B73556-2197-4702-82A8-3E1337DAFBFB:HardwareMode") == t2fixup::SecureBootNvramVar::None);

	// formatShadowManifestPath bounds: "/private/tmp/BuildManifest_T2.plist" is 35
	// chars, so a 36-byte buffer just fits and a 35-byte buffer must fail cleanly.
	char shadowFit[36] {};
	assert(t2fixup::formatShadowManifestPath("/private/tmp", 0, shadowFit, sizeof(shadowFit)));
	assert(strcmp(shadowFit, "/private/tmp/BuildManifest_T2.plist") == 0);
	char shadowShort[35] {};
	assert(!t2fixup::formatShadowManifestPath("/private/tmp", 0, shadowShort, sizeof(shadowShort)));

	// joinRelativeVfsPath bounds: "/a/b" is 4 chars, so it needs a 5-byte buffer;
	// one byte short must fail rather than truncate or overflow.
	char joinFit[5] {};
	assert(t2fixup::joinRelativeVfsPath("/a", "b", joinFit, sizeof(joinFit)));
	assert(strcmp(joinFit, "/a/b") == 0);
	char joinShort[4] {};
	assert(!t2fixup::joinRelativeVfsPath("/a", "b", joinShort, sizeof(joinShort)));
}

void testWifiFirmwareRedirectPolicy() {
	// Process allowlist: exact wifiFirmwareLoader (and 16-char p_comm truncation) only.
	assert(t2fixup::isWifiFirmwareLoaderProcess("wifiFirmwareLoader"));
	assert(t2fixup::isWifiFirmwareLoaderProcess("wifiFirmwareLoad"));
	assert(!t2fixup::isWifiFirmwareLoaderProcess("wifiFirmwareLoader2"));
	assert(!t2fixup::isWifiFirmwareLoaderProcess("wifiFirmwareLoade"));
	assert(!t2fixup::isWifiFirmwareLoaderProcess("airportd"));
	assert(!t2fixup::isWifiFirmwareLoaderProcess(""));
	assert(!t2fixup::isWifiFirmwareLoaderProcess(nullptr));

	// Read-only namei op gate: LOOKUP + read-only ni_op allowlist only (XNU 25.6.0 enum path_operation).
	static_assert(t2fixup::kPathOpOpen == 4U, "OP_OPEN must be 4");
	static_assert(t2fixup::kPathOpAccess == 13U, "OP_ACCESS must be 13");
	static_assert(t2fixup::kPathOpCopyfile == 19U, "OP_COPYFILE must be 19");
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpLookup));
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpOpen));
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpAccess));
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpReadlink));
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpGetattr));
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpCopyfile));
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpGetxattr));
	assert(t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpListxattr));
	assert(t2fixup::isReadOnlyManifestNameiOp(0x100U | t2fixup::kNameiOpLookup, t2fixup::kPathOpOpen));
	assert(!t2fixup::isReadOnlyManifestNameiOp(1U, t2fixup::kPathOpOpen));  // CREATE
	assert(!t2fixup::isReadOnlyManifestNameiOp(2U, t2fixup::kPathOpLookup)); // DELETE
	assert(!t2fixup::isReadOnlyManifestNameiOp(3U, t2fixup::kPathOpLookup)); // RENAME
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 3U));  // OP_STATFS
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 5U));  // OP_LINK
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 6U));  // OP_UNLINK
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 7U));  // OP_RENAME
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 12U)); // OP_SYMLINK
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 17U)); // OP_SETATTR
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 18U)); // OP_TRUNCATE
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 22U)); // OP_REVOKE
	assert(!t2fixup::isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 27U)); // OP_SETXATTR

	// Valid BCM4355 and BCM4377b firmware/NVRAM/CLMB/TxCap and directory paths.
	char out[256] {};
	assert(t2fixup::isWifiFirmwareRedirectCandidate("/usr/share/firmware/wifi/C-4355__s-B2/formosa.trx"));
	assert(t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi/C-4355__s-B2/formosa.trx", out, sizeof(out)));
	assert(strcmp(out, "/usr/local/share/firmware/wifi/C-4355__s-B2/formosa.trx") == 0);

	assert(t2fixup::isWifiFirmwareRedirectCandidate("/usr/share/firmware/wifi/C-4377__s-B3/formosa.clmb"));
	assert(t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi/C-4377__s-B3/formosa.clmb", out, sizeof(out)));
	assert(strcmp(out, "/usr/local/share/firmware/wifi/C-4377__s-B3/formosa.clmb") == 0);

	// Component stat during realpath() on the chip directory itself and redundant slashes.
	assert(t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi//C-4377__s-B3/", out, sizeof(out)));
	assert(strcmp(out, "/usr/local/share/firmware/wifi/C-4377__s-B3") == 0);

	// Already-redirected /usr/local paths must never re-match.
	assert(!t2fixup::isWifiFirmwareRedirectCandidate("/usr/local/share/firmware/wifi/C-4355__s-B2/formosa.trx"));
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/local/share/firmware/wifi/C-4355__s-B2/formosa.trx", out, sizeof(out)));

	// Stock Tahoe chips (4364/4378/4387/4388) and PlatformConfig plists stay untouched.
	assert(!t2fixup::isWifiFirmwareRedirectCandidate("/usr/share/firmware/wifi/C-4364__s-B2/ekans.trx"));
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi/C-4364__s-B2/ekans.trx", out, sizeof(out)));
	assert(!t2fixup::isWifiFirmwareRedirectCandidate("/usr/share/firmware/wifi/formosa-PlatformConfig.plist"));
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi/formosa-PlatformConfig.plist", out, sizeof(out)));

	// Traversal, relative paths, and unrelated parent dirs must be rejected.
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi/C-4355__s-B2/../../etc/passwd", out, sizeof(out)));
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi/C-4355__s-B2/..", out, sizeof(out)));
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "/usr/share/firmware/wifi/C-4355__s-B2/./formosa.trx", out, sizeof(out)));
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "usr/share/firmware/wifi/C-4355__s-B2/formosa.trx", out, sizeof(out)));
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(
	    "/tmp/usr/share/firmware/wifi/C-4355__s-B2/formosa.trx", out, sizeof(out)));

	// Output buffer exact boundary check.
	constexpr const char kIn[] = "/usr/share/firmware/wifi/C-4355__s-B2/a.trx";
	constexpr const char kExpected[] = "/usr/local/share/firmware/wifi/C-4355__s-B2/a.trx";
	char exactFit[sizeof(kExpected)] {};
	assert(t2fixup::shouldRedirectWifiFirmwarePath(kIn, exactFit, sizeof(exactFit)));
	assert(strcmp(exactFit, kExpected) == 0);
	char oneShort[sizeof(kExpected) - 1] {};
	assert(!t2fixup::shouldRedirectWifiFirmwarePath(kIn, oneShort, sizeof(oneShort)));
}

void testDroppedWifiModelPolicy() {
	// Exactly the 5 dropped-Wi-Fi T2 models (BCM4355 + BCM4377b) must match.
	constexpr uint32_t kDroppedWifiApIds[] = { 0x17, 0x37, 0x18, 0x3B, 0x3F };
	for (uint32_t id : kDroppedWifiApIds)
		assert(t2fixup::isDroppedWifiApBoardId(id));

	// Stock-Wi-Fi dropped T2 models (BCM4364) and native Tahoe models must NOT match.
	constexpr uint32_t kNonDroppedWifiApIds[] = {
		0x07, 0x0A, 0x0B, 0x0C, 0x0E,
		0x00, 0x0F, 0x1E, 0x22, 0x23, 0x38, 0x3A, 0x3E, 0xF0, 0xFF,
	};
	for (uint32_t id : kNonDroppedWifiApIds)
		assert(!t2fixup::isDroppedWifiApBoardId(id));

	constexpr const char *kDroppedWifiBridges[] = {
		"j140kap", "j140aap", "j213ap", "j223ap", "j230kap",
	};
	for (const char *m : kDroppedWifiBridges) {
		assert(t2fixup::isDroppedWifiBridgeModel(m, strlen(m)));
		assert(t2fixup::isDroppedWifiBridgeModel(m, strlen(m) + 1));
	}
	assert(t2fixup::isDroppedWifiBridgeModel("J140AAP\0\0", 9));
	assert(t2fixup::isDroppedWifiBridgeModel("J213AP", 6));
	assert(!t2fixup::isDroppedWifiBridgeModel("j140aap", 4)); // truncated span

	constexpr const char *kNonDroppedWifiBridges[] = {
		"j680ap", "j137ap", "j132ap", "j174ap", "j780ap",
		"j152fap", "j160ap", "j185ap", "j185fap", "j214ap", "j214kap", "j215ap",
		"x86legacyap", "", "j140aapx",
	};
	for (const char *m : kNonDroppedWifiBridges)
		assert(!t2fixup::isDroppedWifiBridgeModel(m, strlen(m)));
	assert(!t2fixup::isDroppedWifiBridgeModel("\0\0", 2));
	assert(!t2fixup::isDroppedWifiBridgeModel(nullptr, 0));

	constexpr const char *kDroppedWifiBoardIds[] = {
		"Mac-827FAC58A8FDFA22", // MacBookAir8,1
		"Mac-226CB3C6A851A671", // MacBookAir8,2
		"Mac-53FDB3D8DB8CA971", // MacBookPro15,4
		"Mac-E7203C0F68AA0004", // MacBookPro16,3
		"Mac-0CFF9C7C2B63DF8D", // MacBookAir9,1
	};
	for (const char *b : kDroppedWifiBoardIds) {
		assert(t2fixup::isDroppedWifiBoardId(b, strlen(b)));
		assert(t2fixup::isDroppedWifiBoardId(b, strlen(b) + 1));
	}
	assert(t2fixup::isDroppedWifiBoardId("mac-226cb3c6a851a671\0", 21));
	assert(!t2fixup::isDroppedWifiBoardId("Mac-226CB3C6A851A671", 10));

	constexpr const char *kNonDroppedWifiBoardIds[] = {
		"Mac-937A206F2EE63C01", // MacBookPro15,1
		"Mac-827FB448E656EC26", // MacBookPro15,2
		"Mac-1E7E29AD0135F9BC", // MacBookPro15,3
		"Mac-7BA5B2D9E42DDD94", // iMacPro1,1
		"Mac-7BA5B2DFE22DDD8C", // Macmini8,1
		"Mac-5F9802EFE386AA28", // MacBookPro16,2
		"Mac-E1008331FDC96864", // MacBookPro16,1
		"",
	};
	for (const char *b : kNonDroppedWifiBoardIds)
		assert(!t2fixup::isDroppedWifiBoardId(b, strlen(b)));
	assert(!t2fixup::isDroppedWifiBoardId("\0", 1));
	assert(!t2fixup::isDroppedWifiBoardId(nullptr, 0));
}

void testVfsNameiAndProcessAliasPolicy() {
	using t2fixup::isReadOnlyManifestNameiOp;
	using t2fixup::isVfsManifestAliasProcess;

	constexpr uint32_t kCreate = 1U;
	constexpr uint32_t kDelete = 2U;
	constexpr uint32_t kRename = 3U;

	// Non-mutating LOOKUP path operations must be allowed (even with unrelated upper cn_nameiop bits).
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpLookup));
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpOpen));
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpAccess));
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpReadlink));
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpGetattr));
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpCopyfile));
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpGetxattr));
	assert(isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, t2fixup::kPathOpListxattr));
	assert(isReadOnlyManifestNameiOp(0x100U | t2fixup::kNameiOpLookup, t2fixup::kPathOpOpen));

	// CREATE, DELETE, and RENAME must never be intercepted regardless of ni_op.
	assert(!isReadOnlyManifestNameiOp(kCreate, t2fixup::kPathOpOpen));
	assert(!isReadOnlyManifestNameiOp(kCreate, 5U)); // OP_LINK used by vn_open_auth(O_CREAT)
	assert(!isReadOnlyManifestNameiOp(kDelete, 6U)); // OP_UNLINK
	assert(!isReadOnlyManifestNameiOp(kDelete, t2fixup::kPathOpLookup));
	assert(!isReadOnlyManifestNameiOp(kRename, 7U)); // OP_RENAME
	assert(!isReadOnlyManifestNameiOp(kRename, t2fixup::kPathOpLookup));
	assert(!isReadOnlyManifestNameiOp(0x100U | kCreate, t2fixup::kPathOpOpen));

	// Mutating LOOKUP operations (SETATTR/TRUNCATE/SETXATTR/REMOVEXATTR/EXCHANGEDATA/FSCTL/etc.)
	// must also be rejected so chmod/chown/truncate/setxattr never redirect onto another model's ticket.
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 1U));  // OP_MOUNT
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 2U));  // OP_UNMOUNT
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 5U));  // OP_LINK
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 6U));  // OP_UNLINK
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 7U));  // OP_RENAME
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 17U)); // OP_SETATTR
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 18U)); // OP_TRUNCATE
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 20U)); // OP_MKDIR
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 21U)); // OP_RMDIR
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 23U)); // OP_EXCHANGEDATA
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 25U)); // OP_FSCTL
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 27U)); // OP_SETXATTR
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 28U)); // OP_REMOVEXATTR
	assert(!isReadOnlyManifestNameiOp(t2fixup::kNameiOpLookup, 30U)); // OP_MAXOP

	// Package and archive extractors must be excluded from VFS manifest aliasing.
	assert(!isVfsManifestAliasProcess("system_installd"));
	assert(!isVfsManifestAliasProcess("installd"));
	assert(!isVfsManifestAliasProcess("shove"));
	assert(!isVfsManifestAliasProcess("pkgutil"));
	assert(!isVfsManifestAliasProcess("osinstallersetupd"));
	assert(!isVfsManifestAliasProcess("InstallAssistant"));
	assert(!isVfsManifestAliasProcess("startosinstall"));
	assert(!isVfsManifestAliasProcess("installer"));
	assert(!isVfsManifestAliasProcess("bsdtar"));
	assert(!isVfsManifestAliasProcess("ditto"));
	assert(!isVfsManifestAliasProcess("softwareupdated"));
	assert(!isVfsManifestAliasProcess("mobileassetd"));
	assert(!isVfsManifestAliasProcess("package_script_service"));
	assert(!isVfsManifestAliasProcess("package_script_s"));
	assert(!isVfsManifestAliasProcess("ArchiveService"));

	// Stage 2 / Cryptex / boot processes must remain VFS-scoped, including bootinstalld
	// whose name contains the "installd" substring.
	assert(isVfsManifestAliasProcess("bootinstalld"));
	assert(isVfsManifestAliasProcess("UpdateBrainService"));
	assert(isVfsManifestAliasProcess("com.apple.Mobile"));
	assert(isVfsManifestAliasProcess("com.apple.MobileSoftwareUpdate.CryptegraftService"));
	assert(isVfsManifestAliasProcess("CryptegraftService"));
	assert(isVfsManifestAliasProcess("OSInstaller"));
	assert(isVfsManifestAliasProcess("OSISetup"));
	assert(isVfsManifestAliasProcess("CleanupPreparePathService"));
	assert(isVfsManifestAliasProcess("ramrod"));
	assert(isVfsManifestAliasProcess("cryptexd"));
	assert(isVfsManifestAliasProcess("cryptexctl"));
	assert(isVfsManifestAliasProcess("kernel_task"));
	assert(isVfsManifestAliasProcess("mount_apfs"));
}

void testHashVerifiedManifestPaths() {
	using t2fixup::isHashVerifiedManifestPath;

	// MSU OTA package paths hash-checked during UpdateBrainService VERIFY_START.
	assert(isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4007.wtDvSK/source/boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4087.Yo6nco/source/boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/Volumes/Update/softwareupdate.304/source/boot/BuildManifest.plist"));

	// Backing MobileAsset AssetsV2/.../AssetData/ paths (including vn_getpath() resolutions).
	assert(isHashVerifiedManifestPath(
	    "/System/Library/AssetsV2/com_apple_MobileAsset_MacSoftwareUpdate/"
	    "ff0440331ed2c6d66de5eab0fb6000864b7fc96e.asset/AssetData/boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/System/Volumes/Data/System/Library/AssetsV2/com_apple_MobileAsset_MacSoftwareUpdate/"
	    "ff0440331ed2c6d66de5eab0fb6000864b7fc96e.asset/AssetData/boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/System/Volumes/Update/MobileAsset/AssetsV2/com_apple_MobileAsset_MacSoftwareUpdate/"
	    "abc123.asset/AssetData/boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/System/Library/AssetsV2/com_apple_MobileAsset_MacSplatSoftwareUpdate/"
	    "def456.asset/AssetData/BuildManifest.plist"));

	// Redundant slashes, dot components, traversal into source/, and APFS case-insensitivity.
	assert(isHashVerifiedManifestPath(
	    "/System/Volumes/Update//softwareupdate.4007.wtDvSK///./source//boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4007.wtDvSK/target/../source/boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/System/Volumes/Update/SoftwareUpdate.4007.wtDvSK/Source/boot/BuildManifest.plist"));
	assert(isHashVerifiedManifestPath(
	    "/System/Library/assetsv2/com_apple_MobileAsset_MacSoftwareUpdate/abc.asset/assetdata/boot/BuildManifest.plist"));

	// Deep path (>48 components) exercising the streaming fallback.
	char deepPath[256] {};
	size_t pos = 0;
	for (int i = 0; i < 52; ++i) {
		deepPath[pos++] = '/';
		deepPath[pos++] = 'd';
	}
	snprintf(deepPath + pos, sizeof(deepPath) - pos, "/softwareupdate.99/source/boot/BuildManifest.plist");
	assert(isHashVerifiedManifestPath(deepPath));
	snprintf(deepPath + pos, sizeof(deepPath) - pos, "/softwareupdate.99/target/boot/BuildManifest.plist");
	assert(!isHashVerifiedManifestPath(deepPath));
	snprintf(deepPath + pos, sizeof(deepPath) - pos, "/softwareupdate.99/source/./");
	assert(!isHashVerifiedManifestPath(deepPath));

	// Non-hash-verified manifests must not be skipped.
	assert(!isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4007.wtDvSK/target/boot/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4087.Yo6nco/preflight/source/boot/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4007.wtDvSK/source/../target/boot/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate./source/boot/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4007.wtDvSK/source_copy/boot/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Volumes/Update/softwareupdate.4007.wtDvSK/source/"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Library/AssetsV2/../AssetData/boot/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Library/AssetsV2/com_apple_MobileAsset_MacSoftwareUpdate/abc.asset/AssetData/"));
	assert(!isHashVerifiedManifestPath(
	    "/Volumes/macOS/macOS Install Data/Locked Files/Boot Files/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(
	    "/System/Volumes/Preboot/B71F7492-0AF0-4D57-A30A-0A66F7082373/restore/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath("/private/var/MobileSoftwareUpdate/BuildManifest_T2.plist"));
	assert(!isHashVerifiedManifestPath("/tmp/BuildManifest.plist"));
	assert(!isHashVerifiedManifestPath(""));
	assert(!isHashVerifiedManifestPath(nullptr));
}

void testTargetIdentityProfiles() {
	using t2fixup::TargetIdentityProfile;
	using t2fixup::resolveTargetProfileByBoardId;
	using t2fixup::resolveTargetProfileByBridgeModel;
	using t2fixup::resolveTargetProfileForDroppedApBoardId;
	using t2fixup::resolveTargetProfileForDroppedBoardId;
	using t2fixup::resolveTargetProfileForDroppedBridgeModel;

	struct ExpectedMapping {
		uint32_t droppedApBoardId;
		const char *droppedBridge;
		const char *droppedBoardId;
		const char *targetModel;
		const char *targetBoardId;
		const char *targetBridge;
		uint32_t targetApBoardId;
	};

	constexpr ExpectedMapping kCases[] = {
		{ 0x0B, "j680ap",  "Mac-937A206F2EE63C01", "MacBookPro16,1", "Mac-E1008331FDC96864", "j152fap", 0x3A },
		{ 0x07, "j780ap",  "Mac-1E7E29AD0135F9BC", "MacBookPro16,1", "Mac-E1008331FDC96864", "j152fap", 0x3A },
		{ 0x0C, "j132ap",  "Mac-827FB448E656EC26", "MacBookPro16,2", "Mac-5F9802EFE386AA28", "j214kap", 0x3E },
		{ 0x18, "j213ap",  "Mac-53FDB3D8DB8CA971", "MacBookPro16,2", "Mac-5F9802EFE386AA28", "j214kap", 0x3E },
		{ 0x3B, "j223ap",  "Mac-E7203C0F68AA0004", "MacBookPro16,2", "Mac-5F9802EFE386AA28", "j214kap", 0x3E },
		{ 0x17, "j140kap", "Mac-827FAC58A8FDFA22", "MacBookPro16,2", "Mac-5F9802EFE386AA28", "j214kap", 0x3E },
		{ 0x37, "j140aap", "Mac-226CB3C6A851A671", "MacBookPro16,2", "Mac-5F9802EFE386AA28", "j214kap", 0x3E },
		{ 0x3F, "j230kap", "Mac-0CFF9C7C2B63DF8D", "MacBookPro16,2", "Mac-5F9802EFE386AA28", "j214kap", 0x3E },
		{ 0x0A, "j137ap",  "Mac-7BA5B2D9E42DDD94", "iMac20,2",       "Mac-AF89B6D9451A490B", "j185fap", 0x23 },
		{ 0x0E, "j174ap",  "Mac-7BA5B2DFE22DDD8C", "iMac20,1",       "Mac-CFF7D910A743CAAF", "j185ap",  0x22 },
	};

	for (const auto &c : kCases) {
		const TargetIdentityProfile *byAp = resolveTargetProfileForDroppedApBoardId(c.droppedApBoardId);
		const TargetIdentityProfile *byBridge = resolveTargetProfileForDroppedBridgeModel(c.droppedBridge, strlen(c.droppedBridge));
		const TargetIdentityProfile *byBoard = resolveTargetProfileForDroppedBoardId(c.droppedBoardId, strlen(c.droppedBoardId));
		assert(byAp != nullptr && byBridge != nullptr && byBoard != nullptr);
		assert(byAp == byBridge && byBridge == byBoard);
		assert(strcmp(byAp->model, c.targetModel) == 0);
		assert(strcmp(byAp->boardId, c.targetBoardId) == 0);
		assert(strcmp(byAp->bridgeModel, c.targetBridge) == 0);
		assert(byAp->apBoardId == c.targetApBoardId);
	}

	// Trailing NULs and mixed case from IODeviceTree/NVRAM OSData buffers.
	const TargetIdentityProfile *imacUpper = resolveTargetProfileForDroppedBridgeModel("J137AP\0\0", 8);
	assert(imacUpper != nullptr && strcmp(imacUpper->bridgeModel, "j185fap") == 0);
	const TargetIdentityProfile *miniLower = resolveTargetProfileForDroppedBoardId("mac-7ba5b2dfe22ddd8c\0", 21);
	assert(miniLower != nullptr && strcmp(miniLower->bridgeModel, "j185ap") == 0);

	// Explicit override resolution by bridge model and board ID.
	const TargetIdentityProfile *macPro = resolveTargetProfileByBridgeModel("j160ap");
	assert(macPro != nullptr && strcmp(macPro->model, "MacPro7,1") == 0 &&
	       strcmp(macPro->boardId, "Mac-27AD2F918AE68F61") == 0 && macPro->apBoardId == 0x0F);
	const TargetIdentityProfile *mbp164 = resolveTargetProfileByBridgeModel("J215AP");
	assert(mbp164 != nullptr && strcmp(mbp164->model, "MacBookPro16,4") == 0 &&
	       strcmp(mbp164->boardId, "Mac-A61BADE1FDAD7B05") == 0 && mbp164->apBoardId == 0x38);
	const TargetIdentityProfile *imac201 = resolveTargetProfileByBoardId("mac-cff7d910a743caaf");
	assert(imac201 != nullptr && strcmp(imac201->model, "iMac20,1") == 0 &&
	       strcmp(imac201->bridgeModel, "j185ap") == 0 && imac201->apBoardId == 0x22);
	const TargetIdentityProfile *mbp162ByBoard = resolveTargetProfileByBoardId("Mac-5F9802EFE386AA28");
	assert(mbp162ByBoard != nullptr && strcmp(mbp162ByBoard->bridgeModel, "j214kap") == 0 &&
	       mbp162ByBoard->apBoardId == 0x3E);
	const TargetIdentityProfile *legacy = resolveTargetProfileByBridgeModel("x86legacyap");
	assert(legacy != nullptr && strcmp(legacy->model, "MacBookPro16,2") == 0 && legacy->apBoardId == 0xF0);
	const TargetIdentityProfile *j214 = resolveTargetProfileByBridgeModel("j214ap");
	assert(j214 != nullptr && strcmp(j214->model, "MacBookPro16,2") == 0 && j214->apBoardId == 0x1E);

	// Native/unknown inputs must return nullptr.
	assert(resolveTargetProfileForDroppedApBoardId(0x3E) == nullptr);
	assert(resolveTargetProfileForDroppedApBoardId(0x0F) == nullptr);
	assert(resolveTargetProfileForDroppedBridgeModel("j214kap", 7) == nullptr);
	assert(resolveTargetProfileForDroppedBridgeModel("j137ap", 4) == nullptr);
	assert(resolveTargetProfileForDroppedBridgeModel(nullptr, 0) == nullptr);
	assert(resolveTargetProfileForDroppedBoardId("Mac-5F9802EFE386AA28", 20) == nullptr);
	assert(resolveTargetProfileForDroppedBoardId("\0", 1) == nullptr);
	assert(resolveTargetProfileByBridgeModel("j214") == nullptr);
	assert(resolveTargetProfileByBridgeModel("") == nullptr);
	assert(resolveTargetProfileByBridgeModel(nullptr) == nullptr);
	assert(resolveTargetProfileByBoardId("Mac-0000000000000000") == nullptr);
	assert(resolveTargetProfileByBoardId(nullptr) == nullptr);
}

void testInstallerSysctlProcessPolicy() {
	using t2fixup::isApBoardIdSpoofProcess;
	using t2fixup::isBuildManifestPatchProcess;
	using t2fixup::isHwModelSysctlProcess;
	using t2fixup::isHwTargetSysctlCaller;
	using t2fixup::isInstallerSysctlProcess;

	// Installer, OTA, Bootability, Ramrod, Cryptex, and NRD targets must match.
	assert(isInstallerSysctlProcess("com.apple.MobileSoftwareUpdate.UpdateBrainService"));
	assert(isInstallerSysctlProcess("com.apple.MobileSoftwareUpdate.CleanupPreparePathService"));
	assert(isInstallerSysctlProcess("com.apple.MobileSoftwareUpdate.CryptegraftService"));
	assert(isInstallerSysctlProcess("com.apple.MobileSoftwareUpdate.U")); // 32-char p_name
	assert(isInstallerSysctlProcess("com.apple.MobileSoftwareUpdate.C")); // 32-char p_name
	assert(isInstallerSysctlProcess("com.apple.NRD.UpdateBrainService"));
	assert(isInstallerSysctlProcess("com.apple.mobile.softwareupdated"));
	assert(isInstallerSysctlProcess("NRDUpdated"));
	assert(isInstallerSysctlProcess("UpdateBrainService"));
	assert(isInstallerSysctlProcess("UpdateBrain"));
	assert(isInstallerSysctlProcess("CleanupPreparePathService"));
	assert(isInstallerSysctlProcess("CryptegraftService"));
	assert(isInstallerSysctlProcess("Cryptegraft"));
	assert(isInstallerSysctlProcess("cryptegraft"));
	assert(isInstallerSysctlProcess("OSInstaller"));
	assert(isInstallerSysctlProcess("osinstallersetupd"));
	assert(isInstallerSysctlProcess("osinstallersetup")); // 16-char p_comm
	assert(isInstallerSysctlProcess("OSISetup"));
	assert(isInstallerSysctlProcess("startosinstall"));
	assert(isInstallerSysctlProcess("installer"));
	assert(isInstallerSysctlProcess("Installer Progress"));
	assert(isInstallerSysctlProcess("Installer Progre")); // 16-char p_comm
	assert(isInstallerSysctlProcess("softwareupdated"));
	assert(isInstallerSysctlProcess("InstallAssistant"));
	assert(isInstallerSysctlProcess("system_installd"));
	assert(isInstallerSysctlProcess("installd"));
	assert(isInstallerSysctlProcess("OSUpdateAssistant"));
	assert(isInstallerSysctlProcess("OSUpdateAssistan")); // 16-char p_comm
	assert(isInstallerSysctlProcess("osupdateassistd"));
	assert(isInstallerSysctlProcess("osupdateassist"));
	assert(isInstallerSysctlProcess("macOS Update Assistant"));
	assert(isInstallerSysctlProcess("macOS Update Ass")); // 16-char p_comm
	assert(isInstallerSysctlProcess("macOS-Updateassistent"));
	assert(isInstallerSysctlProcess("macOS-Updateassi")); // 16-char p_comm
	assert(isInstallerSysctlProcess("macOS-Updateass"));
	assert(isInstallerSysctlProcess("mobileassetd"));
	assert(isInstallerSysctlProcess("Install macOS Tahoe"));
	assert(isInstallerSysctlProcess("bootinstalld"));
	assert(isInstallerSysctlProcess("ramrod"));
	assert(isInstallerSysctlProcess("cryptexd"));
	assert(isInstallerSysctlProcess("cryptexctl"));

	// Firmware updaters, T2 comms, runtime audio/Siri, Safari/WebKit, diagnostics,
	// shells, and unrelated com.apple.Mobile* daemons must never match.
	assert(!isInstallerSysctlProcess("bridgeOSUpdate"));
	assert(!isInstallerSysctlProcess("bridgeosupdated"));
	assert(!isInstallerSysctlProcess("bosUpdateProxy"));
	assert(!isInstallerSysctlProcess("bosreporter"));
	assert(!isInstallerSysctlProcess("boswatcher"));
	assert(!isInstallerSysctlProcess("FirmwareUpdateLauncher"));
	assert(!isInstallerSysctlProcess("FirmwareUpdateLa"));
	assert(!isInstallerSysctlProcess("efiupdater"));
	assert(!isInstallerSysctlProcess("remoted"));
	assert(!isInstallerSysctlProcess("eoshostd"));
	assert(!isInstallerSysctlProcess("multiversed"));
	assert(!isInstallerSysctlProcess("xartstorageremoted"));
	assert(!isInstallerSysctlProcess("com.apple.Mobile"));
	assert(!isInstallerSysctlProcess("com.apple.MobileAsset.DownloadService.Builtin"));
	assert(!isInstallerSysctlProcess("com.apple.MobileAsset.AssetServ"));
	assert(!isInstallerSysctlProcess("com.apple.MobileInstallationHelperService"));
	assert(!isInstallerSysctlProcess("Safari"));
	assert(!isInstallerSysctlProcess("com.apple.WebKit.WebContent"));
	assert(!isInstallerSysctlProcess("launchd"));
	assert(!isInstallerSysctlProcess("kernel_task"));
	assert(!isInstallerSysctlProcess("coreaudiod"));
	assert(!isInstallerSysctlProcess("assistantd"));
	assert(!isInstallerSysctlProcess("installer-core"));
	assert(!isInstallerSysctlProcess("installerauthagent"));
	assert(!isInstallerSysctlProcess("installerdiagd"));
	assert(!isInstallerSysctlProcess("installerdiagwatcher"));
	assert(!isInstallerSysctlProcess("cryptexctl.research"));
	assert(!isInstallerSysctlProcess("Install macOSFake"));
	assert(!isInstallerSysctlProcess("sysctl"));
	assert(!isInstallerSysctlProcess("ioreg"));
	assert(!isInstallerSysctlProcess("nvram"));
	assert(!isInstallerSysctlProcess("zsh"));
	assert(!isInstallerSysctlProcess(""));
	assert(!isInstallerSysctlProcess(nullptr));

	// hw.target also matches PID 1 (dyld/libignition before launchd main()) without
	// broadening kern.hv_vmm_present, hw.model, or non-PID-1 callers.
	assert(isHwTargetSysctlCaller(1, "launchd"));
	assert(isHwTargetSysctlCaller(1, ""));
	assert(isHwTargetSysctlCaller(1, nullptr));
	assert(isHwTargetSysctlCaller(512, "com.apple.MobileSoftwareUpdate.UpdateBrainService"));
	assert(isHwTargetSysctlCaller(204, "cryptexd"));
	assert(!isHwTargetSysctlCaller(0, "kernel_task"));
	assert(!isHwTargetSysctlCaller(-1, "launchd"));
	assert(!isHwTargetSysctlCaller(2, "launchd"));
	assert(!isHwTargetSysctlCaller(2, "launchd_sim"));
	assert(!isHwTargetSysctlCaller(42, "bridgeosupdated"));
	assert(!isHwTargetSysctlCaller(99, "Safari"));
	assert(!isHwTargetSysctlCaller(100, "sysctl"));
	assert(!isHwTargetSysctlCaller(101, "remoted"));
	assert(!isHwTargetSysctlCaller(102, "eoshostd"));
	assert(!isHwTargetSysctlCaller(103, ""));
	assert(!isHwTargetSysctlCaller(104, nullptr));

	// hw.model and hw.product include installer/OTA targets plus Seeding's
	// beta-enrollment daemons, without exposing kern.hv_vmm_present, hw.target,
	// ApBoardID, or BuildManifest hooks to those daemons.
	assert(isHwModelSysctlProcess("softwareupdated"));
	assert(isHwModelSysctlProcess("mobileassetd"));
	assert(isHwModelSysctlProcess("com.apple.MobileSoftwareUpdate.UpdateBrainService"));
	assert(isHwModelSysctlProcess("betaenrollmentagent"));
	assert(isHwModelSysctlProcess("betaenrollmentag")); // 16-char p_comm
	assert(isHwModelSysctlProcess("betaenrollmentd"));

	assert(!isInstallerSysctlProcess("betaenrollmentagent"));
	assert(!isInstallerSysctlProcess("betaenrollmentag"));
	assert(!isInstallerSysctlProcess("betaenrollmentd"));
	assert(!isHwTargetSysctlCaller(500, "betaenrollmentagent"));
	assert(!isHwTargetSysctlCaller(501, "betaenrollmentd"));
	assert(!isApBoardIdSpoofProcess("betaenrollmentagent"));
	assert(!isApBoardIdSpoofProcess("betaenrollmentd"));
	assert(!isBuildManifestPatchProcess("betaenrollmentagent"));
	assert(!isBuildManifestPatchProcess("betaenrollmentd"));

	assert(!isHwModelSysctlProcess("betaenrollment"));
	assert(!isHwModelSysctlProcess("betaenrollmentagent2"));
	assert(!isHwModelSysctlProcess("betaenrollmentd2"));
	assert(!isHwModelSysctlProcess("SoftwareUpdateSettingsExtension"));
	assert(!isHwModelSysctlProcess("bridgeosupdated"));
	assert(!isHwModelSysctlProcess("Safari"));
	assert(!isHwModelSysctlProcess("launchd"));
	assert(!isHwModelSysctlProcess("kernel_task"));
	assert(!isHwModelSysctlProcess("sysctl"));
	assert(!isHwModelSysctlProcess(""));
	assert(!isHwModelSysctlProcess(nullptr));
}

void testVfsNameiPathClassification() {
	using t2fixup::VfsNameiPathKind;
	using t2fixup::classifyVfsNameiPath;
	using t2fixup::hasManifestAliasToken;

	auto refClassify = [](const char *path, bool checkWifi) -> VfsNameiPathKind {
		if (!path || path[0] == '\0')
			return VfsNameiPathKind::None;
		if (checkWifi && t2fixup::isWifiFirmwareRedirectCandidate(path))
			return VfsNameiPathKind::WifiFirmware;
		if (strstr(path, "BuildManifest.plist") != nullptr)
			return VfsNameiPathKind::BuildManifest;
		static constexpr const char *kEx[] = {
			"USBCUpdater", "UpdateBundle", "AssetData", ".bom", "Config.plist", "Locked Files"
		};
		for (const char *ex : kEx) {
			if (strstr(path, ex) != nullptr)
				return VfsNameiPathKind::None;
		}
		if (strstr(path, "trustcache") != nullptr && strstr(path, ".im4m") == nullptr)
			return VfsNameiPathKind::None;
		static constexpr const char *kInc[] = {
			"root_hash", "RootHash", ".im4m", "mtree", "manifest", "Manifest"
		};
		for (const char *inc : kInc) {
			if (strstr(path, inc) != nullptr)
				return VfsNameiPathKind::ManifestCandidate;
		}
		return VfsNameiPathKind::None;
	};

	assert(classifyVfsNameiPath(nullptr, 0, false) == VfsNameiPathKind::None);
	assert(classifyVfsNameiPath("", 0, true) == VfsNameiPathKind::None);

	// Exact behavioral equivalence across ordinary, Wi-Fi, BuildManifest, include, exclude, and mixed paths.
	constexpr const char *kPaths[] = {
		"/",
		"/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
		"/Users/user/Library/Application Support/Google/Chrome/Default/Cache/Cache_Data/f_0012a4",
		"/Users/user/Library/Application Support/Google/Chrome/Default/Extensions/abc/1.0/manifest.json",
		"/usr/share/firmware/wifi/C-4355__s-C1/formosa.trx",
		"/usr/share/firmware/wifi/C-4377__s-B3/formosa.clmb",
		"/usr/local/share/firmware/wifi/C-4355__s-C1/formosa.trx",
		"usr/share/firmware/wifi/C-4355__s-C1/formosa.trx",
		"/usr/share/firmware/wifi/C-4355__s-C1/BuildManifest.plist",
		"/usr/share/firmware/wifi/C-4377__s-B3/apticket.j213ap.im4m",
		"/Volumes/macOS/macOS Install Data/Locked Files/Boot Files/BuildManifest.plist",
		"/System/Library/AssetsV2/com_apple_MobileAsset_MacSoftwareUpdate/abc.asset/AssetData/boot/BuildManifest.plist",
		"/System/Volumes/Preboot/UUID/restore/BuildManifest.plist",
		"/private/var/MobileSoftwareUpdate/BuildManifest_T2.plist",
		"/System/Volumes/Preboot/UUID/boot/System/Library/Caches/com.apple.kernelcaches/root_hash.j680ap.im4m",
		"/System/Volumes/Preboot/UUID/boot/RootHash.Mac-937A206F2EE63C01",
		"/System/Volumes/Preboot/UUID/usr/standalone/firmware/apticket.j680ap.im4m",
		"/System/Volumes/Preboot/UUID/boot/mtree.j137ap",
		"/System/Volumes/Preboot/UUID/boot/manifest.j174ap",
		"/System/Volumes/Preboot/UUID/boot/Manifest.j780ap",
		"/System/Volumes/Preboot/UUID/boot/BaseSystem.dmg.x86.trustcache",
		"/System/Volumes/Preboot/UUID/boot/BaseSystem.dmg.x86.trustcache.j680ap.im4m",
		"/tmp/manifest_dir/BaseSystem.dmg.x86.trustcache.j680ap.im4m",
		"/tmp/trustcache/manifest.j680ap",
		"/tmp/USBCUpdater/manifest.j680ap",
		"/tmp/UpdateBundle/apticket.j680ap.im4m",
		"/tmp/AssetData/apticket.j680ap.im4m",
		"/tmp/manifest.bom",
		"/tmp/Config.plist/manifest.j680ap",
		"/Volumes/macOS/macOS Install Data/Locked Files/apticket.j680ap.im4m",
		"/tmp/Manifest/BuildManifest.plist",
		"BuildManifest.plist",
		".im4m",
		"mtree",
		"root_hash",
		"RootHash",
		"manifest",
		"Manifest",
	};

	for (const char *p : kPaths) {
		size_t len = strlen(p);
		assert(classifyVfsNameiPath(p, len, false) == refClassify(p, false));
		assert(classifyVfsNameiPath(p, len, true) == refClassify(p, true));
	}

	// Spot-check key classifications explicitly.
	auto classify = [](const char *s, bool checkWifi) {
		return classifyVfsNameiPath(s, strlen(s), checkWifi);
	};
	auto hasToken = [](const char *s) {
		return hasManifestAliasToken(s, strlen(s));
	};

	assert(classify("/usr/share/firmware/wifi/C-4355__s-C1/formosa.trx", true) ==
	       VfsNameiPathKind::WifiFirmware);
	assert(classify("/usr/share/firmware/wifi/C-4355__s-C1/formosa.trx", false) ==
	       VfsNameiPathKind::None);
	assert(classify("/Volumes/macOS/macOS Install Data/Locked Files/Boot Files/BuildManifest.plist", true) ==
	       VfsNameiPathKind::BuildManifest);
	assert(classify("/System/Volumes/Preboot/UUID/boot/BaseSystem.dmg.x86.trustcache.j680ap.im4m", false) ==
	       VfsNameiPathKind::ManifestCandidate);
	assert(classify("/System/Volumes/Preboot/UUID/boot/BaseSystem.dmg.x86.trustcache", false) ==
	       VfsNameiPathKind::None);

	// hasManifestAliasToken must match every dropped T2 bridge model and board ID (any case)
	// while rejecting ordinary non-Apple manifest paths such as Chrome extension manifest.json.
	assert(!hasManifestAliasToken(nullptr, 0));
	assert(!hasManifestAliasToken("", 0));
	assert(!hasToken("j680a"));
	assert(!hasToken(
	    "/Users/user/Library/Application Support/Google/Chrome/Default/Extensions/cjpalhdlnbpafiamejdnhcphjbkeiagm/1.61.0_0/manifest.json"));
	assert(!hasToken("/tmp/myj680ap/manifest.plist")); // not on token boundary
	assert(!hasToken("/tmp/myMac-937A206F2EE63C01/manifest.plist"));

	for (size_t i = 0; i < t2fixup::kDroppedIdentityCount; ++i) {
		char buf[128] {};
		snprintf(buf, sizeof(buf), "/System/Volumes/Preboot/apticket.%s.im4m",
		         t2fixup::kDroppedT2Identities[i].bridgeModel);
		assert(hasToken(buf));
		snprintf(buf, sizeof(buf), "/System/Volumes/Preboot/apticket.%s.im4m",
		         t2fixup::kDroppedT2Identities[i].apTarget);
		assert(hasToken(buf));
	}
	assert(hasToken("/boot/Mac-937A206F2EE63C01.im4m"));
	assert(hasToken("/boot/mac-937a206f2ee63c01.im4m"));
	assert(hasToken("j680ap"));
	assert(hasToken("Mac-937A206F2EE63C01"));
}

void testLegacyApTicketFallbackFormatting() {
	using t2fixup::VfsNameiPathKind;
	using t2fixup::classifyVfsNameiPath;
	using t2fixup::formatLegacyApTicketFallbackPath;
	using t2fixup::hasManifestAliasToken;

	char out[256] {};

	// Relative openat() filenames used by dyld/libignition (_cryptex_open) for all
	// 4 dropped T2 models whose target migrated away from j214kap in 1.2.1.
	const char *migratedTargets[] = { "j152fap", "j185ap", "j185fap" };
	for (const char *target : migratedTargets) {
		char rel[64] {};
		snprintf(rel, sizeof(rel), "apticket.%s.im4m", target);
		size_t relLen = strlen(rel);
		assert(classifyVfsNameiPath(rel, relLen, false) == VfsNameiPathKind::ManifestCandidate);
		assert(hasManifestAliasToken(rel, relLen));
		assert(formatLegacyApTicketFallbackPath(rel, relLen, target, "j214kap", out, sizeof(out)));
		assert(strcmp(out, "apticket.j214kap.im4m") == 0);

		char absPath[160] {};
		snprintf(absPath, sizeof(absPath),
		         "/System/Volumes/Preboot/AAAA-BBBB/cryptex1/current/apticket.%s.im4m", target);
		assert(formatLegacyApTicketFallbackPath(absPath, strlen(absPath), target, "j214kap", out, sizeof(out)));
		assert(strcmp(out, "/System/Volumes/Preboot/AAAA-BBBB/cryptex1/current/apticket.j214kap.im4m") == 0);

		char relSub[96] {};
		snprintf(relSub, sizeof(relSub), "downlevel/current/apticket.%s.im4m", target);
		assert(formatLegacyApTicketFallbackPath(relSub, strlen(relSub), target, "j214kap", out, sizeof(out)));
		assert(strcmp(out, "downlevel/current/apticket.j214kap.im4m") == 0);
	}

	// Case-insensitive matching on filename prefix/model/suffix.
	const char *upper = "/System/Volumes/Preboot/UUID/cryptex1/current/APTICKET.J152FAP.IM4M";
	assert(formatLegacyApTicketFallbackPath(upper, strlen(upper), "j152fap", "j214kap", out, sizeof(out)));
	assert(strcmp(out, "/System/Volumes/Preboot/UUID/cryptex1/current/apticket.j214kap.im4m") == 0);

	// Models that remained on j214kap must not trigger fallback.
	const char *same = "apticket.j214kap.im4m";
	assert(!formatLegacyApTicketFallbackPath(same, strlen(same), "j214kap", "j214kap", out, sizeof(out)));
	assert(!formatLegacyApTicketFallbackPath(same, strlen(same), "J214KAP", "j214kap", out, sizeof(out)));

	// Reject non-matching targets, ECID-suffixed names, extra prefixes/suffixes, and non-tickets.
	const char *rejected[] = {
		"apticket.j680ap.im4m",
		"apticket.j214kap.im4m",
		"apticket.j152fap.1234ABCD.im4m",
		"apticket.j152fap.im4m.bak",
		"myapticket.j152fap.im4m",
		"apticket.j152fap.der",
		"/System/Volumes/Preboot/UUID/cryptex1/current/BuildManifest.plist",
		"/System/Volumes/Preboot/UUID/cryptex1/current/os.dmg",
		"",
	};
	for (const char *p : rejected) {
		assert(!formatLegacyApTicketFallbackPath(p, strlen(p), "j152fap", "j214kap", out, sizeof(out)));
	}

	// Null and tight-buffer boundary checks.
	assert(!formatLegacyApTicketFallbackPath(nullptr, 0, "j152fap", "j214kap", out, sizeof(out)));
	assert(!formatLegacyApTicketFallbackPath("apticket.j152fap.im4m", 21, nullptr, "j214kap", out, sizeof(out)));
	assert(!formatLegacyApTicketFallbackPath("apticket.j152fap.im4m", 21, "j152fap", nullptr, out, sizeof(out)));
	assert(!formatLegacyApTicketFallbackPath("apticket.j152fap.im4m", 21, "j152fap", "j214kap", nullptr, sizeof(out)));
	assert(!formatLegacyApTicketFallbackPath("apticket.j152fap.im4m", 21, "j152fap", "j214kap", out, 0));

	// Exact-fit vs 1-byte-short buffer for "apticket.j214kap.im4m" (21 chars + NUL = 22).
	char exact[22] {};
	assert(!formatLegacyApTicketFallbackPath("apticket.j185ap.im4m", 20, "j185ap", "j214kap", exact, 21));
	assert(formatLegacyApTicketFallbackPath("apticket.j185ap.im4m", 20, "j185ap", "j214kap", exact, 22));
	assert(strcmp(exact, "apticket.j214kap.im4m") == 0);
}

} // namespace

int main(int argc, char **argv) {
	testNormalizeVfsPath();
	testRelativeAndShadowPaths();
	testDroppedTableIntegrity();
	testMultiVariantAndApBoardIdCloning();
	testRecoverFrom1026MangledManifest();
	testPreferredOverrideAndFallback();
	testMalformedInputs();
	testApBoardIdPolicy();
	testBuildManifestProcessPolicy();
	testSecureBootNvramKeyClassification();
	testSpanAndBufferBoundaries();
	testVfsNameiAndProcessAliasPolicy();
	testHashVerifiedManifestPaths();
	testWifiFirmwareRedirectPolicy();
	testDroppedWifiModelPolicy();
	testTargetIdentityProfiles();
	testInstallerSysctlProcessPolicy();
	testVfsNameiPathClassification();
	testLegacyApTicketFallbackFormatting();
	printf("All synthetic manifest tests passed.\n");

	if (argc >= 3 && strcmp(argv[1], "--patch-file") == 0) {
		testFileRoundTrip(argv[2], (argc >= 4) ? argv[3] : nullptr, false);
	} else if (argc >= 3 && strcmp(argv[1], "--expect-covered") == 0) {
		testFileRoundTrip(argv[2], nullptr, true);
	}
	return 0;
}
