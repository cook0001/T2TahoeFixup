#include "t2_vfs.hpp"
#include "t2_config.hpp"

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

namespace {

constexpr const char *kShadowManifestPrefix = "/private/tmp/BuildManifest_T2";
constexpr size_t kShadowSlotCount = 4;
constexpr size_t kMaxManifestSize = 4 * 1024 * 1024;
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

using t_vnodeLookup = int (*)(const char *path, int flags, vnode_t *vpp, vfs_context_t ctx);
using t_namei = int (*)(void *ndp);
using t_csValidatePage = void (*)(vnode_t vp, void *pager, uint64_t page_offset, const void *data,
                                  int *cs_validated, int *cs_tainted, int *cs_nx);

t_vnodeLookup orgVnodeLookup = nullptr;
t_namei orgNamei = nullptr;
t_csValidatePage orgCsValidatePage = nullptr;

ShadowSlot sShadowSlots[kShadowSlotCount] {};
thread_t sManifestBuilderThread = nullptr;

bool isShadowManifestPath(const char *path) {
	return path && strncmp(path, kShadowManifestPrefix, strlen(kShadowManifestPrefix)) == 0;
}

const char *findShadowPathForSource(const char *sourcePath) {
	if (!sourcePath)
		return nullptr;
	for (size_t i = 0; i < kShadowSlotCount; ++i) {
		if (__atomic_load_n(&sShadowSlots[i].ready, __ATOMIC_ACQUIRE) &&
		    strcmp(sShadowSlots[i].sourcePath, sourcePath) == 0) {
			return sShadowSlots[i].shadowPath;
		}
	}
	return nullptr;
}

bool isCurrentThreadManifestBuilder() {
	thread_t self = current_thread();
	return self && __atomic_load_n(&sManifestBuilderThread, __ATOMIC_ACQUIRE) == self;
}

bool acquireManifestBuilder() {
	thread_t self = current_thread();
	thread_t expected = nullptr;
	if (!self)
		return false;
	return __atomic_compare_exchange_n(&sManifestBuilderThread, &expected, self,
	                                     false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

void releaseManifestBuilder() {
	__atomic_store_n(&sManifestBuilderThread, nullptr, __ATOMIC_RELEASE);
}

bool isTokenBoundary(char c) {
	return c == '\0' || c == '/' || c == '.' || c == '-' || c == '_';
}

bool isHexChar(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

const char *findMemCaseInsensitive(const char *haystack, size_t haystackLen,
                                   const char *needle, size_t needleLen) {
	if (!haystack || !needle || needleLen == 0 || haystackLen < needleLen)
		return nullptr;

	size_t limit = haystackLen - needleLen;
	for (size_t i = 0; i <= limit; ++i) {
		size_t j = 0;
		while (j < needleLen && asciiLower(haystack[i + j]) == asciiLower(needle[j]))
			++j;
		if (j == needleLen)
			return haystack + i;
	}
	return nullptr;
}

const char *findMemExact(const char *haystack, size_t haystackLen,
                         const char *needle, size_t needleLen) {
	if (!haystack || !needle || needleLen == 0 || haystackLen < needleLen)
		return nullptr;

	size_t limit = haystackLen - needleLen;
	for (size_t i = 0; i <= limit; ++i) {
		if (memcmp(haystack + i, needle, needleLen) == 0)
			return haystack + i;
	}
	return nullptr;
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
		"USBCUpdater", "UpdateBundle", "AssetData", ".bom", "Config.plist", "Locked Files", "trustcache"
	};
	for (const char *ex : kExcluded) {
		if (strstr(path, ex) != nullptr)
			return false;
	}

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

size_t countTagOccurrences(const char *buf, size_t len, const char *tag, size_t tagLen) {
	size_t count = 0;
	size_t pos = 0;
	while (pos + tagLen <= len) {
		const char *hit = findMemCaseInsensitive(buf + pos, len - pos, tag, tagLen);
		if (!hit)
			break;
		++count;
		pos = static_cast<size_t>(hit - buf) + tagLen;
	}
	return count;
}

bool findTemplateDict(const char *arrayStart, const char *arrayEnd, const char *tag, size_t tagLen,
                      const char **dictOutStart, const char **dictOutEnd) {
	constexpr const char kDictOpen[] = "<dict>";
	constexpr const char kDictClose[] = "</dict>";
	constexpr size_t kDictOpenLen = sizeof(kDictOpen) - 1;
	constexpr size_t kDictCloseLen = sizeof(kDictClose) - 1;

	int depth = 0;
	const char *curStart = nullptr;
	const char *p = arrayStart;

	while (p < arrayEnd) {
		size_t rem = static_cast<size_t>(arrayEnd - p);
		if (rem >= kDictOpenLen && memcmp(p, kDictOpen, kDictOpenLen) == 0) {
			if (depth == 0)
				curStart = p;
			++depth;
			p += kDictOpenLen;
			continue;
		}
		if (rem >= kDictCloseLen && memcmp(p, kDictClose, kDictCloseLen) == 0) {
			if (depth > 0)
				--depth;
			if (depth == 0 && curStart != nullptr) {
				const char *curEnd = p + kDictCloseLen;
				size_t dlen = static_cast<size_t>(curEnd - curStart);
				if (dlen >= tagLen && findMemCaseInsensitive(curStart, dlen, tag, tagLen) != nullptr) {
					*dictOutStart = curStart;
					*dictOutEnd = curEnd;
					return true;
				}
				curStart = nullptr;
			}
			p += kDictCloseLen;
			continue;
		}
		++p;
	}
	return false;
}

bool cloneManifestBuffer(const char *src, size_t srcLen, char **outBuf, size_t *outLen, size_t *outAllocSize) {
	if (!src || srcLen == 0 || !outBuf || !outLen || !outAllocSize)
		return false;

	constexpr const char kBuildIdsKey[] = "<key>BuildIdentities</key>";
	constexpr const char kArrayOpen[] = "<array>";
	constexpr const char kArrayClose[] = "</array>";

	const char *keyPos = findMemExact(src, srcLen, kBuildIdsKey, sizeof(kBuildIdsKey) - 1);
	if (!keyPos)
		return false;

	const char *srcEnd = src + srcLen;
	const char *arrayOpen = findMemExact(keyPos, static_cast<size_t>(srcEnd - keyPos),
	                                     kArrayOpen, sizeof(kArrayOpen) - 1);
	if (!arrayOpen)
		return false;

	const char *arrayBody = arrayOpen + (sizeof(kArrayOpen) - 1);
	const char *arrayClose = nullptr;
	int depth = 1;
	for (const char *p = arrayBody; p < srcEnd;) {
		size_t rem = static_cast<size_t>(srcEnd - p);
		if (rem >= sizeof(kArrayOpen) - 1 && memcmp(p, kArrayOpen, sizeof(kArrayOpen) - 1) == 0) {
			++depth;
			p += sizeof(kArrayOpen) - 1;
		} else if (rem >= sizeof(kArrayClose) - 1 && memcmp(p, kArrayClose, sizeof(kArrayClose) - 1) == 0) {
			--depth;
			if (depth == 0) {
				arrayClose = p;
				break;
			}
			p += sizeof(kArrayClose) - 1;
		} else {
			++p;
		}
	}
	if (!arrayClose || arrayClose <= arrayBody)
		return false;

	char tmplModel[32] {};
	strlcpy(tmplModel, state.activeBridgeModel, sizeof(tmplModel));
	char tmplTag[64] {};
	int tagChars = snprintf(tmplTag, sizeof(tmplTag), "<string>%s</string>", tmplModel);
	if (tagChars <= 0 || static_cast<size_t>(tagChars) >= sizeof(tmplTag))
		return false;

	const char *dictStart = nullptr;
	const char *dictEnd = nullptr;
	if (!findTemplateDict(arrayBody, arrayClose, tmplTag, static_cast<size_t>(tagChars), &dictStart, &dictEnd)) {
		if (strcmp(tmplModel, kDefaultBridgeModel) == 0)
			return false;
		strlcpy(tmplModel, kDefaultBridgeModel, sizeof(tmplModel));
		tagChars = snprintf(tmplTag, sizeof(tmplTag), "<string>%s</string>", tmplModel);
		if (tagChars <= 0 || static_cast<size_t>(tagChars) >= sizeof(tmplTag))
			return false;
		if (!findTemplateDict(arrayBody, arrayClose, tmplTag, static_cast<size_t>(tagChars), &dictStart, &dictEnd))
			return false;
	}

	size_t dictLen = static_cast<size_t>(dictEnd - dictStart);
	size_t tmplTagLen = static_cast<size_t>(tagChars);
	size_t tmplModelLen = strlen(tmplModel);
	size_t maxDroppedLen = 0;
	for (size_t i = 0; i < kDroppedBoardCount; ++i) {
		size_t l = strlen(kDroppedBoardModels[i]);
		if (l > maxDroppedLen)
			maxDroppedLen = l;
	}

	size_t replCount = countTagOccurrences(dictStart, dictLen, tmplTag, tmplTagLen);
	size_t extraPerRepl = (maxDroppedLen > tmplModelLen) ? (maxDroppedLen - tmplModelLen) : 0;
	size_t maxCloneLen = dictLen + replCount * extraPerRepl + 1;
	if (maxCloneLen > (kMaxManifestSize * 4))
		return false;

	size_t allocSize = srcLen + kDroppedBoardCount * maxCloneLen + 1;
	char *buf = static_cast<char *>(IOMalloc(allocSize));
	if (!buf)
		return false;

	size_t outPos = 0;
	auto appendBytes = [&](const void *bytes, size_t n) -> bool {
		if (outPos + n >= allocSize)
			return false;
		memcpy(buf + outPos, bytes, n);
		outPos += n;
		return true;
	};

	size_t prefixLen = static_cast<size_t>(arrayClose - src);
	if (!appendBytes(src, prefixLen)) {
		IOFree(buf, allocSize);
		return false;
	}

	for (size_t i = 0; i < kDroppedBoardCount; ++i) {
		const char *dropModel = kDroppedBoardModels[i];
		char replTag[64] {};
		int replChars = snprintf(replTag, sizeof(replTag), "<string>%s</string>", dropModel);
		if (replChars <= 0 || static_cast<size_t>(replChars) >= sizeof(replTag)) {
			IOFree(buf, allocSize);
			return false;
		}
		if (!appendBytes("\n", 1)) {
			IOFree(buf, allocSize);
			return false;
		}

		size_t dPos = 0;
		while (dPos < dictLen) {
			const char *hit = findMemCaseInsensitive(dictStart + dPos, dictLen - dPos, tmplTag, tmplTagLen);
			if (!hit) {
				if (!appendBytes(dictStart + dPos, dictLen - dPos)) {
					IOFree(buf, allocSize);
					return false;
				}
				break;
			}
			size_t chunkLen = static_cast<size_t>(hit - (dictStart + dPos));
			if (chunkLen > 0 && !appendBytes(dictStart + dPos, chunkLen)) {
				IOFree(buf, allocSize);
				return false;
			}
			if (!appendBytes(replTag, static_cast<size_t>(replChars))) {
				IOFree(buf, allocSize);
				return false;
			}
			dPos += chunkLen + tmplTagLen;
		}
	}

	size_t suffixLen = static_cast<size_t>(srcEnd - arrayClose);
	if (!appendBytes(arrayClose, suffixLen)) {
		IOFree(buf, allocSize);
		return false;
	}
	buf[outPos] = '\0';

	*outBuf = buf;
	*outLen = outPos;
	*outAllocSize = allocSize;
	return true;
}

bool autoPatchBuildManifest(vnode_t vp, vfs_context_t ctx, const char *sourcePath, const char **outShadowPath) {
	if (outShadowPath)
		*outShadowPath = nullptr;
	if (!vp || !ctx || !sourcePath || sourcePath[0] == '\0' || vnode_vtype(vp) != VREG)
		return false;

	if (const char *existingShadow = findShadowPathForSource(sourcePath)) {
		if (outShadowPath)
			*outShadowPath = existingShadow;
		return true;
	}

	struct vnode_attr va {};
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	if (vnode_getattr(vp, &va, ctx) != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size))
		return false;

	uint64_t fileSize64 = va.va_data_size;
	if (fileSize64 == 0 || fileSize64 > kMaxManifestSize)
		return false;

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

	constexpr const char kProbeTag[] = "<string>j680ap</string>";
	if (findMemCaseInsensitive(srcBuf, fileSize, kProbeTag, sizeof(kProbeTag) - 1) != nullptr) {
		IOFree(srcBuf, srcAlloc);
		return true;
	}

	char *patchedBuf = nullptr;
	size_t patchedLen = 0;
	size_t patchedAlloc = 0;
	bool cloned = cloneManifestBuffer(srcBuf, fileSize, &patchedBuf, &patchedLen, &patchedAlloc);
	IOFree(srcBuf, srcAlloc);
	if (!cloned || !patchedBuf)
		return false;

	int writeErr = EOVERFLOW;
	if (patchedLen <= INT32_MAX) {
		int wresid = 0;
		writeErr = vn_rdwr(UIO_WRITE, vp, patchedBuf, static_cast<int>(patchedLen), 0, UIO_SYSSPACE,
		                   0, vfs_context_ucred(ctx), &wresid, vfs_context_proc(ctx));
		if (writeErr == 0 && wresid == 0) {
			VATTR_INIT(&va);
			VATTR_SET(&va, va_data_size, patchedLen);
			vnode_setattr(vp, &va, ctx);
			SYSLOG("t2fixup", "autoPatchBuildManifest: in-place injected %zu identities (%zu -> %zu bytes)",
			       kDroppedBoardCount, fileSize, patchedLen);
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
		       kShadowSlotCount, sourcePath);
		IOFree(patchedBuf, patchedAlloc);
		return false;
	}

	ShadowSlot &slot = sShadowSlots[slotIdx];
	if (slotIdx == 0)
		strlcpy(slot.shadowPath, "/private/tmp/BuildManifest_T2.plist", sizeof(slot.shadowPath));
	else
		snprintf(slot.shadowPath, sizeof(slot.shadowPath), "/private/tmp/BuildManifest_T2_%zu.plist", slotIdx);

	SYSLOG("t2fixup", "autoPatchBuildManifest: in-place write failed (%d), deploying shadow manifest %s",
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

	strlcpy(slot.sourcePath, sourcePath, sizeof(slot.sourcePath));
	__atomic_store_n(&slot.ready, true, __ATOMIC_RELEASE);
	if (outShadowPath)
		*outShadowPath = slot.shadowPath;
	SYSLOG("t2fixup", "autoPatchBuildManifest: shadow manifest deployed to %s (%zu bytes)",
	       slot.shadowPath, patchedLen);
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
		if (acquireManifestBuilder()) {
			autoPatchBuildManifest(*vpp, ctx, lookupPath, &shadowPath);
			releaseManifestBuilder();
		} else {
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

__attribute__((noinline)) int nameiAliasedPath(void *rawNdp, const char *pathBuf) {
	char aliasBuf[kVfsPathMax] {};
	if (shouldAliasManifest(pathBuf, aliasBuf, sizeof(aliasBuf))) {
		SYSLOG_COND(state.isDebug, "t2fixup", "namei: aliased manifest %s -> %s", pathBuf, aliasBuf);
		return callNameiWithPath(rawNdp, aliasBuf);
	}
	return orgNamei(rawNdp);
}

int hookNamei(void *rawNdp) {
	if (!orgNamei)
		return EINVAL;

	auto *ndp = static_cast<T2NameiData *>(rawNdp);
	if (!ndp || !ndp->ni_dirp || state.isDormant || isCurrentThreadManifestBuilder())
		return orgNamei(rawNdp);

	char pathBuf[kVfsPathMax] {};
	size_t copied = 0;
	int copyErr = 0;
	if (ndp->ni_segflg == UIO_USERSPACE || ndp->ni_segflg == UIO_USERSPACE32 || ndp->ni_segflg == UIO_USERSPACE64) {
		copyErr = copyinstr(ndp->ni_dirp, pathBuf, sizeof(pathBuf), &copied);
	} else {
		copyErr = copystr(reinterpret_cast<const void *>(ndp->ni_dirp), pathBuf, sizeof(pathBuf), &copied);
	}
	if (copyErr != 0 || pathBuf[0] == '\0' || isShadowManifestPath(pathBuf))
		return orgNamei(rawNdp);

	bool isManifestPath = strstr(pathBuf, "BuildManifest.plist") != nullptr;
	if (!isManifestPath && !isManifestCandidatePath(pathBuf))
		return orgNamei(rawNdp);

	if (!isProcessScopedForVfs())
		return orgNamei(rawNdp);

	if (isManifestPath) {
		const char *shadowPath = findShadowPathForSource(pathBuf);
		if (!shadowPath && acquireManifestBuilder()) {
			vfs_context_t ctx = vfs_context_current();
			vnode_t vp = nullptr;
			if (vnode_open(pathBuf, FREAD, 0, 0, &vp, ctx) == 0 && vp) {
				autoPatchBuildManifest(vp, ctx, pathBuf, &shadowPath);
				vnode_close(vp, FREAD, ctx);
			}
			releaseManifestBuilder();
		}
		if (shadowPath) {
			SYSLOG_COND(state.isDebug, "t2fixup", "namei: redirecting %s -> shadow %s",
			            pathBuf, shadowPath);
			return callNameiWithPath(rawNdp, shadowPath);
		}
	}

	return nameiAliasedPath(rawNdp, pathBuf);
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
