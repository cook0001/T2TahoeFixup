#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>

#include "t2_acm.hpp"
#include "t2_config.hpp"
#include "t2_identity.hpp"
#include "t2_vfs.hpp"

namespace {

const char *kextPathACM =
	"/System/Library/Extensions/AppleCredentialManager.kext/Contents/MacOS/AppleCredentialManager";
const char *kextPathEfiNvram =
	"/System/Library/Extensions/AppleEFIRuntime.kext/Contents/PlugIns/AppleEFINVRAM.kext/Contents/MacOS/AppleEFINVRAM";

KernelPatcher::KextInfo kextList[] = {
	{
		"com.apple.driver.AppleCredentialManager",
		&kextPathACM,
		1,
		{true, false, false, false, false, false},
		{},
		KernelPatcher::KextInfo::Unloaded
	},
	{
		"com.apple.driver.AppleEFINVRAM",
		&kextPathEfiNvram,
		1,
		{true, false, false, false, false, false},
		{},
		KernelPatcher::KextInfo::Unloaded
	},
};

void processKernel(KernelPatcher &patcher) {
	if (getKernelVersion() < KernelVersion::Tahoe) {
		t2fixup::state.isDormant = true;
		return;
	}

	t2fixup::checkNativeSupport();
	if (t2fixup::state.isNativeSupported) {
		SYSLOG("t2fixup", "Native model officially Tahoe-supported; skipping all hooks");
		return;
	}

	t2fixup::hookAcmSymbols(patcher, KernelPatcher::KernelID);

	if (t2fixup::state.isDormant) {
		SYSLOG("t2fixup", "Staying dormant; sysctl and VFS hooks disabled");
		return;
	}

	if (!t2fixup::installSysctlHooks(patcher))
		return;

	t2fixup::installNvramHooks(patcher);
	t2fixup::injectDeviceTreeProperties();
	t2fixup::injectIOServiceProperties();
	t2fixup::installVfsHooks(patcher);

	SYSLOG("t2fixup", "Kernel initialization complete");
}

void onPatcherLoad(void *, KernelPatcher &patcher) {
	processKernel(patcher);
}

void onKextLoad(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (getKernelVersion() < KernelVersion::Tahoe || t2fixup::state.isNativeSupported ||
	    index == KernelPatcher::KextInfo::Unloaded) {
		return;
	}

	if (index == kextList[0].loadIndex && !t2fixup::state.noAcmFix)
		t2fixup::hookAcmSymbols(patcher, index, address, size);
	else if (index == kextList[1].loadIndex && !t2fixup::state.isDormant && !t2fixup::state.noApBoardFix)
		t2fixup::hookEfiNvramSymbols(patcher, index, address, size);
}

#ifndef T2_BUILD_TAG
#define T2_BUILD_TAG "local"
#endif

void pluginStart() {
	SYSLOG("t2fixup", "T2TahoeFixup %s (%s) starting", xStringify(MODULE_VERSION), T2_BUILD_TAG);

	if (getKernelVersion() < KernelVersion::Tahoe)
		return;

	t2fixup::readBootArguments();

	auto err = lilu.onPatcherLoad(onPatcherLoad, nullptr);
	if (err != LiluAPI::Error::NoError) {
		SYSLOG("t2fixup", "Failed to register onPatcherLoad callback (%d)", err);
	}

	err = lilu.onKextLoad(kextList, arrsize(kextList), onKextLoad, nullptr);
	if (err != LiluAPI::Error::NoError) {
		SYSLOG("t2fixup", "Failed to register onKextLoad callback (%d)", err);
	}
}

const char *bootargOff[] = { "-t2tahoefixupoff", "-t2off" };
const char *bootargDebug[] = { "-t2tahoefixupdbg", "-t2dbg" };
const char *bootargBeta[] = { "-t2tahoefixupbeta", "-t2beta" };

} // namespace

PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
	bootargOff,
	arrsize(bootargOff),
	bootargDebug,
	arrsize(bootargDebug),
	bootargBeta,
	arrsize(bootargBeta),
	KernelVersion::Tahoe,
	KernelVersion::Tahoe,
	pluginStart
};
