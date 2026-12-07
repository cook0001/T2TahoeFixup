#include "t2_vfs.hpp"
#include "t2_config.hpp"
#include "t2_manifest.hpp"

#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

namespace t2fixup {

static_assert(kDroppedIdentityCount == kDroppedBoardCount, "Dropped T2 table size mismatch");

namespace {

constexpr const char *kShadowManifestPrefix = "/private/tmp/BuildManifest_T2";
constexpr size_t kShadowSlotCount = 4;
constexpr size_t kPatchedCacheCount = 8;
constexpr size_t kVfsPathMax = 1024;

// Prefix layout of XNU struct nameidata (ni_dirp at +0x00, ni_segflg at +0x08).
struct T2NameiData {
	user_addr_t ni_dirp;
	enum uio_seg ni_segflg;
};

struct ShadowSlot {
	char sourcePath[kVfsPathMax];
	char shadowPath[64];
	bool ready;
};

struct PatchedCacheEntry {
	char normalizedPath[kVfsPathMax];
	uint64_t fileSize;
	int64_t mtimeSec;
	bool valid;
};

using t_vnodeLookup = int (*)(const char *path, int flags, vnode_t *vpp, vfs_context_t ctx);
using t_namei = int (*)(void *ndp);
using t_csValidatePage = void (*)(vnode_t vp, void *pager, uint64_t page_offset, const void *data,
                                  int *cs_validated, int *cs_tainted, int *cs_nx);

t_vnodeLookup orgVnodeLookup = nullptr;
t_namei orgNamei = nullptr;
t_csValidatePage orgCsValidatePage = nullptr;

ShadowSlot sShadowSlots[kShadowSlotCount] {};
PatchedCacheEntry sPatchedCache[kPatchedCacheCount] {};
size_t sPatchedCacheNext = 0;
IOLock *sManifestLock = nullptr;
thread_t sManifestBuilderThread = nullptr;

void *kernelManifestAlloc(size_t size) {
	return IOMalloc(size);
}

void kernelManifestFree(void *ptr, size_t size) {
	if (ptr)
		IOFree(ptr, size);
}

bool isShadowManifestPath(const char *path) {
	return path && strncmp(path, kShadowManifestPrefix, strlen(kShadowManifestPrefix)) == 0;
}

const char *findShadowPathForSource(const char *sourcePath) {
	if (!sourcePath)
		return nullptr;
	for (size_t i = 0; i < kShadowSlotCount; ++i) {
		if (__atomic_load_n(&sShadowSlots[i].ready, __ATOMIC_ACQUIRE) &&
		    normalizedPathEquals(sShadowSlots[i].sourcePath, sourcePath)) {
			return sShadowSlots[i].shadowPath;
		}
	}
	return nullptr;
}

bool isCachedPatched(const char *normPath, uint64_t fileSize, int64_t mtimeSec) {
	for (size_t i = 0; i < kPatchedCacheCount; ++i) {
		if (sPatchedCache[i].valid &&
		    sPatchedCache[i].fileSize == fileSize &&
		    sPatchedCache[i].mtimeSec == mtimeSec &&
		    strcmp(sPatchedCache[i].normalizedPath, normPath) == 0) {
			return true;
		}
	}
	return false;
}

void recordCachedPatched(const char *normPath, uint64_t fileSize, int64_t mtimeSec) {
	for (size_t i = 0; i < kPatchedCacheCount; ++i) {
		if (sPatchedCache[i].valid && strcmp(sPatchedCache[i].normalizedPath, normPath) == 0) {
			sPatchedCache[i].fileSize = fileSize;
			sPatchedCache[i].mtimeSec = mtimeSec;
			return;
		}
	}
	PatchedCacheEntry &slot = sPatchedCache[sPatchedCacheNext % kPatchedCacheCount];
	++sPatchedCacheNext;
	strlcpy(slot.normalizedPath, normPath, sizeof(slot.normalizedPath));
	slot.fileSize = fileSize;
	slot.mtimeSec = mtimeSec;
	slot.valid = true;
}

bool isCurrentThreadManifestBuilder() {
	thread_t self = current_thread();
	return self && __atomic_load_n(&sManifestBuilderThread, __ATOMIC_ACQUIRE) == self;
}

class ManifestLockGuard {
public:
	ManifestLockGuard() : locked_(false) {
		if (sManifestLock) {
			IOLockLock(sManifestLock);
			__atomic_store_n(&sManifestBuilderThread, current_thread(), __ATOMIC_RELEASE);
			locked_ = true;
		}
	}

	~ManifestLockGuard() {
		if (locked_) {
			__atomic_store_n(&sManifestBuilderThread, nullptr, __ATOMIC_RELEASE);
			IOLockUnlock(sManifestLock);
		}
	}

	ManifestLockGuard(const ManifestLockGuard &) = delete;
	ManifestLockGuard &operator=(const ManifestLockGuard &) = delete;

	bool locked() const {
		return locked_;
	}

private:
	bool locked_;
};

bool isTokenBoundary(char c) {
	return c == '\0' || c == '/' || c == '.' || c == '-' || c == '_';
}

bool isHexChar(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

const char *findTokenCaseInsensitive(const char *path, size_t pathLen, const char *token, size_t tokenLen) {
	if (tokenLen == 0 || pathLen < tokenLen)
		return nullptr;

	size_t limit = pathLen - tokenLen;
	for (size_t i = 0; i <= limit; ++i) {
		size_t j = 0;
		while (j < tokenLen && asciiLower(path[i + j]) == asciiLower(token[j]))
			++j;
		if (j == tokenLen) {
			bool leftOk = (i == 0) || isTokenBoundary(path[i - 1]);
			bool rightOk = (i + tokenLen == pathLen) || isTokenBoundary(path[i + tokenLen]);
			if (leftOk && rightOk)
				return path + i;
		}
	}
	return nullptr;
}

bool replaceSpan(const char *path, size_t pathLen, size_t matchOff, size_t matchLen,
                 const char *replacement, char *outPath, size_t outSize) {
	size_t replLen = strlen(replacement);
	size_t tailLen = pathLen - (matchOff + matchLen);
	size_t totalLen = matchOff + replLen + tailLen;
	if (totalLen + 1 > outSize)
		return false;

	memcpy(outPath, path, matchOff);
	memcpy(outPath + matchOff, replacement, replLen);
	memcpy(outPath + matchOff + replLen, path + matchOff + matchLen, tailLen + 1);
	return true;
}

bool isManifestCandidatePath(const char *path) {
	static constexpr const char *kExcluded[] = {
		"USBCUpdater", "UpdateBundle", "AssetData", ".bom", "Config.plist", "Locked Files"
	};
	for (const char *ex : kExcluded) {
		if (strstr(path, ex) != nullptr)
			return false;
	}

	// Exclude raw trustcache payloads, but allow per-model trustcache .im4m manifests
	// (e.g. BaseSystem.dmg.x86.trustcache.<model>.im4m).
	if (strstr(path, "trustcache") != nullptr && strstr(path, ".im4m") == nullptr)
		return false;

	static constexpr const char *kIncluded[] = {
		"root_hash", "RootHash", ".im4m", "mtree", "manifest", "Manifest"
	};
	for (const char *inc : kIncluded) {
		if (strstr(path, inc) != nullptr)
			return true;
	}
	return false;
}

bool isProcessScopedForVfs() {
	char procName[64] {};
	proc_selfname(procName, sizeof(procName));
	procName[sizeof(procName) - 1] = '\0';
	return !(isStage1UnarchiveProcess(procName) && !isStage2UpdateProcess(procName));
}

bool shouldAliasManifest(const char *path, char *outPath, size_t outSize) {
	if (!path || !outPath || outSize == 0)
		return false;

	if (!isManifestCandidatePath(path))
		return false;

	size_t pathLen = strlen(path);

	for (size_t i = 0; kDroppedBoardIds[i] != nullptr; ++i) {
		size_t tokLen = strlen(kDroppedBoardIds[i]);
		if (const char *m = findTokenCaseInsensitive(path, pathLen, kDroppedBoardIds[i], tokLen))
			return replaceSpan(path, pathLen, static_cast<size_t>(m - path), tokLen,
			                   state.activeBoardId, outPath, outSize);
	}

	constexpr size_t kBoardIdLen = 20; // "Mac-" + 16 hex digits
	if (pathLen >= kBoardIdLen) {
		size_t limit = pathLen - kBoardIdLen;
		for (size_t i = 0; i <= limit; ++i) {
			if (asciiLower(path[i]) != 'm' || asciiLower(path[i + 1]) != 'a' ||
			    asciiLower(path[i + 2]) != 'c' || path[i + 3] != '-') {
				continue;
			}
			bool hexOk = true;
			for (size_t k = 4; k < kBoardIdLen; ++k) {
				if (!isHexChar(path[i + k])) {
					hexOk = false;
					break;
				}
			}
			if (!hexOk)
				continue;
			bool leftOk = (i == 0) || isTokenBoundary(path[i - 1]);
			bool rightOk = (i + kBoardIdLen == pathLen) || isTokenBoundary(path[i + kBoardIdLen]);
			if (!leftOk || !rightOk)
				continue;
			if (!isNativeTahoeBoardId(path + i, kBoardIdLen))
				return replaceSpan(path, pathLen, i, kBoardIdLen, state.activeBoardId, outPath, outSize);
		}
	}

	for (size_t i = 0; kDroppedBoardModels[i] != nullptr; ++i) {
		size_t tokLen = strlen(kDroppedBoardModels[i]);
		if (const char *m = findTokenCaseInsensitive(path, pathLen, kDroppedBoardModels[i], tokLen))
			return replaceSpan(path, pathLen, static_cast<size_t>(m - path), tokLen,
			                   state.activeBridgeModel, outPath, outSize);
	}

	return false;
}

__attribute__((noinline)) bool autoPatchBuildManifest(vnode_t vp, vfs_context_t ctx,
                                                      const char *sourcePath, bool allowInPlace,
                                                      const char **outShadowPath) {
	if (outShadowPath)
		*outShadowPath = nullptr;
	if (!vp || !ctx || !sourcePath || sourcePath[0] == '\0' || vnode_vtype(vp) != VREG)
		return false;

	char normPath[kVfsPathMax] {};
	const char *canonicalPath = normalizeVfsPath(sourcePath, normPath, sizeof(normPath)) ? normPath : sourcePath;

	if (const char *existingShadow = findShadowPathForSource(canonicalPath)) {
		if (outShadowPath)
			*outShadowPath = existingShadow;
		return true;
	}

	struct vnode_attr va {};
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	VATTR_WANTED(&va, va_modify_time);
	if (vnode_getattr(vp, &va, ctx) != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size))
		return false;

	uint64_t fileSize64 = va.va_data_size;
	int64_t mtimeSec = VATTR_IS_SUPPORTED(&va, va_modify_time) ? static_cast<int64_t>(va.va_modify_time.tv_sec) : 0;
	if (VATTR_IS_SUPPORTED(&va, va_modify_time) && isCachedPatched(canonicalPath, fileSize64, mtimeSec))
		return true;

	if (fileSize64 == 0 || fileSize64 > kMaxManifestSize) {
		SYSLOG_COND(state.isDebug, "t2fixup", "autoPatchBuildManifest: skipping %s (size=%llu, limit=%zu)",
		            canonicalPath, static_cast<unsigned long long>(fileSize64), kMaxManifestSize);
		return false;
	}

	size_t fileSize = static_cast<size_t>(fileSize64);
	size_t srcAlloc = fileSize + 1;
	char *srcBuf = static_cast<char *>(IOMalloc(srcAlloc));
	if (!srcBuf)
		return false;

	int aresid = 0;
	int err = vn_rdwr(UIO_READ, vp, srcBuf, static_cast<int>(fileSize), 0, UIO_SYSSPACE,
	                  0, vfs_context_ucred(ctx), &aresid, vfs_context_proc(ctx));
	if (err != 0 || aresid != 0) {
		IOFree(srcBuf, srcAlloc);
		return false;
	}
	srcBuf[fileSize] = '\0';

	char *patchedBuf = nullptr;
	size_t patchedLen = 0;
	size_t patchedAlloc = 0;
	size_t clonedCount = 0;
	CloneManifestResult cloneRes = cloneBuildManifest(srcBuf, fileSize,
	                                                  state.activeBridgeModel, kDefaultBridgeModel,
	                                                  kernelManifestAlloc, kernelManifestFree,
	                                                  &patchedBuf, &patchedLen, &patchedAlloc, &clonedCount);
	IOFree(srcBuf, srcAlloc);

	if (cloneRes == CloneManifestResult::AlreadyCovered) {
		if (VATTR_IS_SUPPORTED(&va, va_modify_time))
			recordCachedPatched(canonicalPath, fileSize64, mtimeSec);
		return true;
	}
	if (cloneRes != CloneManifestResult::Patched || !patchedBuf)
		return false;

	int writeErr = EROFS;
	if (allowInPlace && patchedLen <= INT32_MAX) {
		int wresid = 0;
		writeErr = vn_rdwr(UIO_WRITE, vp, patchedBuf, static_cast<int>(patchedLen), 0, UIO_SYSSPACE,
		                   0, vfs_context_ucred(ctx), &wresid, vfs_context_proc(ctx));
		if (writeErr == 0 && wresid == 0) {
			VATTR_INIT(&va);
			VATTR_SET(&va, va_data_size, patchedLen);
			vnode_setattr(vp, &va, ctx);

			VATTR_INIT(&va);
			VATTR_WANTED(&va, va_modify_time);
			if (vnode_getattr(vp, &va, ctx) == 0 && VATTR_IS_SUPPORTED(&va, va_modify_time)) {
				recordCachedPatched(canonicalPath, patchedLen, static_cast<int64_t>(va.va_modify_time.tv_sec));
			}

			SYSLOG("t2fixup", "autoPatchBuildManifest: in-place injected %zu identities into %s (%zu -> %zu bytes)",
			       clonedCount, canonicalPath, fileSize, patchedLen);
			IOFree(patchedBuf, patchedAlloc);
			return true;
		}
	}

	size_t slotIdx = kShadowSlotCount;
	for (size_t i = 0; i < kShadowSlotCount; ++i) {
		if (!sShadowSlots[i].ready) {
			slotIdx = i;
			break;
		}
	}
	if (slotIdx >= kShadowSlotCount) {
		SYSLOG("t2fixup", "autoPatchBuildManifest: all %zu shadow slots occupied; skipping %s",
		       kShadowSlotCount, canonicalPath);
		IOFree(patchedBuf, patchedAlloc);
		return false;
	}

	ShadowSlot &slot = sShadowSlots[slotIdx];
	if (slotIdx == 0)
		strlcpy(slot.shadowPath, "/private/tmp/BuildManifest_T2.plist", sizeof(slot.shadowPath));
	else
		snprintf(slot.shadowPath, sizeof(slot.shadowPath), "/private/tmp/BuildManifest_T2_%zu.plist", slotIdx);

	SYSLOG("t2fixup", "autoPatchBuildManifest: in-place write skipped/failed (%d), deploying shadow manifest %s",
	       writeErr, slot.shadowPath);

	vnode_t shadowVp = nullptr;
	int openErr = vnode_open(slot.shadowPath, O_CREAT | O_TRUNC | FWRITE, 0644, 0, &shadowVp, ctx);
	if (openErr != 0 || !shadowVp) {
		SYSLOG("t2fixup", "autoPatchBuildManifest: shadow vnode_open failed (%d)", openErr);
		IOFree(patchedBuf, patchedAlloc);
		return false;
	}

	int shadowResid = 0;
	int shadowWriteErr = (patchedLen <= INT32_MAX)
	                         ? vn_rdwr(UIO_WRITE, shadowVp, patchedBuf, static_cast<int>(patchedLen), 0,
	                                   UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &shadowResid, vfs_context_proc(ctx))
	                         : EOVERFLOW;
	vnode_close(shadowVp, FWRITE, ctx);
	IOFree(patchedBuf, patchedAlloc);

	if (shadowWriteErr != 0 || shadowResid != 0) {
		SYSLOG("t2fixup", "autoPatchBuildManifest: shadow write failed (%d)", shadowWriteErr);
		return false;
	}

	strlcpy(slot.sourcePath, canonicalPath, sizeof(slot.sourcePath));
	__atomic_store_n(&slot.ready, true, __ATOMIC_RELEASE);
	if (outShadowPath)
		*outShadowPath = slot.shadowPath;
	SYSLOG("t2fixup", "autoPatchBuildManifest: shadow manifest deployed to %s (%zu identities, %zu bytes)",
	       slot.shadowPath, clonedCount, patchedLen);
	return true;
}

__attribute__((noinline)) int lookupWithAliasAndPatch(const char *path, int flags, vnode_t *vpp,
                                                      vfs_context_t ctx, bool isManifestPath) {
	char aliasBuf[kVfsPathMax] {};
	const char *lookupPath = path;
	if (shouldAliasManifest(path, aliasBuf, sizeof(aliasBuf))) {
		SYSLOG_COND(state.isDebug, "t2fixup", "vnode_lookup: aliased manifest %s -> %s", path, aliasBuf);
		lookupPath = aliasBuf;
	}

	int rc = orgVnodeLookup(lookupPath, flags, vpp, ctx);
	if (rc == 0 && vpp && *vpp && (isManifestPath || strstr(lookupPath, "BuildManifest.plist") != nullptr)) {
		const char *shadowPath = nullptr;
		{
			ManifestLockGuard guard;
			if (guard.locked())
				autoPatchBuildManifest(*vpp, ctx, lookupPath, true, &shadowPath);
			else
				shadowPath = findShadowPathForSource(lookupPath);
		}
		if (shadowPath) {
			vnode_put(*vpp);
			*vpp = nullptr;
			return orgVnodeLookup(shadowPath, flags, vpp, ctx);
		}
	}
	return rc;
}

int hookVnodeLookup(const char *path, int flags, vnode_t *vpp, vfs_context_t ctx) {
	if (!orgVnodeLookup)
		return ENOENT;

	if (!path || state.isDormant || isCurrentThreadManifestBuilder() || isShadowManifestPath(path))
		return orgVnodeLookup(path, flags, vpp, ctx);

	bool isManifestPath = strstr(path, "BuildManifest.plist") != nullptr;
	if (!isManifestPath && !isManifestCandidatePath(path))
		return orgVnodeLookup(path, flags, vpp, ctx);

	if (!isProcessScopedForVfs())
		return orgVnodeLookup(path, flags, vpp, ctx);

	if (isManifestPath) {
		if (const char *shadowPath = findShadowPathForSource(path)) {
			SYSLOG_COND(state.isDebug, "t2fixup", "vnode_lookup: redirecting %s -> shadow %s",
			            path, shadowPath);
			return orgVnodeLookup(shadowPath, flags, vpp, ctx);
		}
	}

	return lookupWithAliasAndPatch(path, flags, vpp, ctx, isManifestPath);
}

int callNameiWithPath(void *rawNdp, const char *redirectPath) {
	if (!orgNamei)
		return EINVAL;

	auto *ndp = static_cast<T2NameiData *>(rawNdp);
	user_addr_t savedDirp = ndp->ni_dirp;
	enum uio_seg savedSeg = ndp->ni_segflg;
	ndp->ni_dirp = reinterpret_cast<user_addr_t>(redirectPath);
	ndp->ni_segflg = UIO_SYSSPACE;
	int rc = orgNamei(rawNdp);
	ndp->ni_dirp = savedDirp;
	ndp->ni_segflg = savedSeg;
	return rc;
}

__attribute__((noinline)) int nameiAliasedPath(void *rawNdp, const char *pathBuf, bool *didHandle) {
	char aliasBuf[kVfsPathMax] {};
	if (shouldAliasManifest(pathBuf, aliasBuf, sizeof(aliasBuf))) {
		SYSLOG_COND(state.isDebug, "t2fixup", "namei: aliased manifest %s -> %s", pathBuf, aliasBuf);
		*didHandle = true;
		return callNameiWithPath(rawNdp, aliasBuf);
	}
	return 0;
}

// Isolated stack frame so normal pass-through namei() calls pop pathBuf before orgNamei runs.
__attribute__((noinline)) int handleNameiIntercept(void *rawNdp, bool *didHandle) {
	auto *ndp = static_cast<T2NameiData *>(rawNdp);
	char pathBuf[kVfsPathMax] {};
	size_t copied = 0;
	int copyErr = 0;
	if (ndp->ni_segflg == UIO_USERSPACE || ndp->ni_segflg == UIO_USERSPACE32 || ndp->ni_segflg == UIO_USERSPACE64) {
		copyErr = copyinstr(ndp->ni_dirp, pathBuf, sizeof(pathBuf), &copied);
	} else {
		copyErr = copystr(reinterpret_cast<const void *>(ndp->ni_dirp), pathBuf, sizeof(pathBuf), &copied);
	}
	if (copyErr != 0 || pathBuf[0] == '\0' || isShadowManifestPath(pathBuf))
		return 0;

	bool isManifestPath = strstr(pathBuf, "BuildManifest.plist") != nullptr;
	if (!isManifestPath && !isManifestCandidatePath(pathBuf))
		return 0;

	if (!isProcessScopedForVfs())
		return 0;

	if (isManifestPath) {
		const char *shadowPath = findShadowPathForSource(pathBuf);
		if (!shadowPath) {
			ManifestLockGuard guard;
			if (guard.locked()) {
				shadowPath = findShadowPathForSource(pathBuf);
				if (!shadowPath) {
					vfs_context_t ctx = vfs_context_current();
					vnode_t vp = nullptr;
					int openMode = FREAD | FWRITE;
					int openErr = vnode_open(pathBuf, openMode, 0, 0, &vp, ctx);
					if (openErr != 0 || !vp) {
						vp = nullptr;
						if (openErr == EROFS || openErr == EACCES || openErr == EPERM) {
							openMode = FREAD;
							openErr = vnode_open(pathBuf, openMode, 0, 0, &vp, ctx);
						}
					}
					if (openErr == 0 && vp) {
						autoPatchBuildManifest(vp, ctx, pathBuf, (openMode & FWRITE) != 0, &shadowPath);
						vnode_close(vp, openMode, ctx);
					}
				}
			}
		}
		if (shadowPath) {
			SYSLOG_COND(state.isDebug, "t2fixup", "namei: redirecting %s -> shadow %s",
			            pathBuf, shadowPath);
			*didHandle = true;
			return callNameiWithPath(rawNdp, shadowPath);
		}
		return 0;
	}

	return nameiAliasedPath(rawNdp, pathBuf, didHandle);
}

int hookNamei(void *rawNdp) {
	if (!orgNamei)
		return EINVAL;

	auto *ndp = static_cast<T2NameiData *>(rawNdp);
	if (!ndp || !ndp->ni_dirp || state.isDormant || isCurrentThreadManifestBuilder())
		return orgNamei(rawNdp);

	bool didHandle = false;
	int rc = handleNameiIntercept(rawNdp, &didHandle);
	if (didHandle)
		return rc;

	return orgNamei(rawNdp);
}

struct Stage2Site {
	const char *name;
	const uint8_t *prefix;
	size_t prefixLen;
	size_t gap;
	const uint8_t *suffix;
	size_t suffixLen;
};

constexpr uint8_t kFwPrefix[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec
};
constexpr uint8_t kFwSuffix[] = { 0x49, 0x89, 0xd4, 0x49, 0x89, 0xfd };
constexpr uint8_t kRomPrefix[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x49, 0x89, 0xd6, 0x49, 0x89, 0xff
};
constexpr uint8_t kManifestPrefix[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
	0x18, 0x48, 0x89, 0xd3, 0x49, 0x89, 0xff
};
constexpr uint8_t kMsuPrefix[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec
};
constexpr uint8_t kMsuSuffix[] = { 0x48, 0x89, 0x95, 0x20 };
constexpr uint8_t kMsuCleanupPrefix[] = {
	0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
	0x18, 0x49, 0x89, 0xff
};

constexpr Stage2Site kStage2Sites[] = {
	{ "OSIUpdateFirmwareElement",               kFwPrefix,         sizeof(kFwPrefix),         4, kFwSuffix,  sizeof(kFwSuffix)  },
	{ "OSIVerifyROMElement",                    kRomPrefix,        sizeof(kRomPrefix),        0, nullptr,    0                  },
	{ "OSIInstallPersonalizedManifestsElement", kManifestPrefix,   sizeof(kManifestPrefix),   0, nullptr,    0                  },
	{ "OSIMSUInstallElement",                   kMsuPrefix,        sizeof(kMsuPrefix),        4, kMsuSuffix, sizeof(kMsuSuffix) },
	{ "OSIMSUCleanupElement",                   kMsuCleanupPrefix, sizeof(kMsuCleanupPrefix), 0, nullptr,    0                  },
};

bool isStage2BinaryVnode(vnode_t vp) {
	static constexpr const char *kTargets[] = {
		"OSInstaller", "osinstallersetupd", "OSUpdateAssistant",
		"osupdateassistd", "UpdateBrain", "MobileSoftwareUpdate"
	};
	const char *vname = vnode_getname(vp);
	if (!vname)
		return false;

	bool match = false;
	for (const char *t : kTargets) {
		if (strstr(vname, t) != nullptr) {
			match = true;
			break;
		}
	}
	vnode_putname(vname);
	return match;
}

bool isStage2CallerProc() {
	char procName[32] {};
	proc_selfname(procName, sizeof(procName));
	procName[sizeof(procName) - 1] = '\0';
	if (strcmp(procName, "installer") == 0)
		return true;

	static constexpr const char *kProcs[] = {
		"OSInstaller", "osinstall", "OSUpdateAssistant",
		"osupdateassist", "UpdateBrain", "MobileSoftwareUpdate"
	};
	for (const char *p : kProcs) {
		if (strstr(procName, p) != nullptr)
			return true;
	}
	return false;
}

bool performStage2Replacements(vnode_t vp, const void *pageData, size_t pageSize) {
	if (!vp || !pageData || pageSize < 16 || state.isNativeSupported || state.isDormant)
		return false;

	if (!isStage2CallerProc() || !isStage2BinaryVnode(vp))
		return false;

	auto *bytes = static_cast<uint8_t *>(const_cast<void *>(pageData));
	bool patchedAny = false;

	for (size_t off = 0; off + 16 <= pageSize; ++off) {
		bool isPatchedStub = (bytes[off] == 0xb0 && bytes[off + 1] == 0x01 && bytes[off + 2] == 0xc3);
		bool isPrologue = (bytes[off] == 0x55);
		if (!isPatchedStub && !isPrologue)
			continue;

		for (const auto &site : kStage2Sites) {
			size_t totalLen = site.prefixLen + site.gap + site.suffixLen;
			if (off + totalLen > pageSize)
				continue;

			bool prefixMatch = isPatchedStub
			                       ? (memcmp(bytes + off + 3, site.prefix + 3, site.prefixLen - 3) == 0)
			                       : (memcmp(bytes + off, site.prefix, site.prefixLen) == 0);
			if (!prefixMatch)
				continue;

			if (site.suffixLen > 0 &&
			    memcmp(bytes + off + site.prefixLen + site.gap, site.suffix, site.suffixLen) != 0) {
				continue;
			}

			patchedAny = true;
			if (isPatchedStub)
				continue;

			MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock);
			bytes[off] = 0xb0;
			bytes[off + 1] = 0x01;
			bytes[off + 2] = 0xc3;
			MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);

			SYSLOG("t2fixup", "Stage 2: patched -[%s runReturningError:] (b0 01 c3) at offset 0x%zx",
			       site.name, off);
		}
	}

	return patchedAny;
}

void hookCsValidatePage(vnode_t vp, void *pager, uint64_t pageOffset, const void *data,
                        int *csValidated, int *csTainted, int *csNx) {
	if (orgCsValidatePage)
		orgCsValidatePage(vp, pager, pageOffset, data, csValidated, csTainted, csNx);

	if (performStage2Replacements(vp, data, PAGE_SIZE)) {
		if (csValidated)
			*csValidated = 1;
		if (csTainted)
			*csTainted = 0;
	}
}

} // namespace

void installVfsHooks(KernelPatcher &patcher) {
	if (!sManifestLock) {
		sManifestLock = IOLockAlloc();
		if (!sManifestLock)
			SYSLOG("t2fixup", "Failed to allocate manifest mutex; BuildManifest patching disabled");
	}

	if (state.enableCsPage) {
		KernelPatcher::RouteRequest csReq("_cs_validate_page", hookCsValidatePage, orgCsValidatePage);
		if (patcher.routeMultipleLong(KernelPatcher::KernelID, &csReq, 1)) {
			SYSLOG("t2fixup", "Stage 2 cs_validate_page route installed (-t2cspage)");
		} else {
			SYSLOG("t2fixup", "Failed to route _cs_validate_page (%d)", patcher.getError());
			patcher.clearError();
			orgCsValidatePage = nullptr;
		}
	} else {
		SYSLOG("t2fixup", "Stage 2 cs_validate_page route disabled by default (use -t2cspage to enable)");
	}

	KernelPatcher::RouteRequest lookupReq("_vnode_lookup", hookVnodeLookup, orgVnodeLookup);
	if (patcher.routeMultiple(KernelPatcher::KernelID, &lookupReq, 1)) {
		SYSLOG("t2fixup", "Hooked _vnode_lookup successfully");
	} else {
		SYSLOG("t2fixup", "Failed to hook _vnode_lookup (%d)", patcher.getError());
		patcher.clearError();
		orgVnodeLookup = nullptr;
	}

	KernelPatcher::RouteRequest nameiReq("_namei", hookNamei, orgNamei);
	if (patcher.routeMultiple(KernelPatcher::KernelID, &nameiReq, 1)) {
		SYSLOG("t2fixup", "Hooked _namei successfully");
	} else {
		SYSLOG("t2fixup", "Failed to hook _namei (%d)", patcher.getError());
		patcher.clearError();
		orgNamei = nullptr;
	}
}

} // namespace t2fixup
