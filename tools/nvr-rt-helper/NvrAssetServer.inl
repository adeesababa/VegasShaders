#pragma once
// UNOFFICIAL 2026-12-06 (1.10-assetbank): 64-bit asynchronous Vulkan Asset & Memory Server.
// Included inside anonymous namespace in NvrRtHelper.cpp (uses VulkanDevice, FindMemoryType, OpenLog, Log, ExeDir).

#include "NvrAssetProtocol.h"
#include "NvrAssetBsa.inl"
#include "NvrAssetDds.inl"
#include "NvrAssetEsm.inl"
#include "NvrAssetNif.inl"

namespace NvrAsset {

struct ServerResource {
	VkImage        image = VK_NULL_HANDLE;
	VkBuffer       buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	uint64_t       timelineVal = 0;
};

struct AssetServerCtx {
	VulkanDevice   vk;
	VkQueue        queue = VK_NULL_HANDLE;
	VkCommandPool  cmdPool = VK_NULL_HANDLE;
	VkCommandBuffer cmdBuf = VK_NULL_HANDLE;
	VkFence        cmdFence = VK_NULL_HANDLE;
	VkSemaphore    semDone = VK_NULL_HANDLE;
	uint64_t       nextTimeline = 0;

	PFN_vkGetMemoryWin32HandleKHR getMemoryWin32Handle = nullptr;
	PFN_vkGetSemaphoreCounterValue getSemaphoreCounter = nullptr;

	HANDLE         parentProc = nullptr;
	HANDLE         shmHandle = nullptr;
	NvrAssetShared* shared = nullptr;
	HANDLE         bulkHandle = nullptr;
	uint8_t*       bulkPtr = nullptr;
	HANDLE         reqEvent = nullptr;
	HANDLE         doneEvent = nullptr;

	Buffer         staging;
	NvrBsa::AssetFilesystem fs;
	struct CachedSubmesh {
		uint32_t firstIndex;
		uint32_t indexCount;
		int32_t  vertexOffset;
		uint32_t flags;
		float    bmin[3];
		float    bmax[3];
		float    emit[3];
		float    specPower;
		float    alphaRef;
		int32_t  nifShapeIdx = -1;
		std::string nodeName;
		std::string diffuseTex;
		std::string normalTex;
		std::string glowTex;
		std::string rmaosTex;
		std::string envMaskTex;
		float envMapScale = 0.0f;
	};

	struct OuterMeshEntry {
		bool tried = false;
		std::vector<CachedSubmesh> subs;
	};

	struct OuterGrassMeshEntry {
		bool tried = false;
		std::vector<NvrNif::ParsedSubmesh> subs;
	};

	struct ExportedBuf {
		VkBuffer       buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkBufferUsageFlags usage = 0;
		VkDeviceSize   size = 0;
		VkDeviceSize   allocSize = 0;
		uint32_t       memTypeIndex = 0;
	};

	uint64_t       nextResourceId = 1;
	std::unordered_map<uint64_t, ServerResource> resources;
	std::vector<ServerResource> deferredReleases;

	// Outer-ring LOD 64-bit mega-buffers & ESM/NIF state (terrain/grass slots explicitly owned by client)
	static constexpr uint32_t kMaxAllVerts       = 8388608u;  // 512 MiB * 64B vertices
	static constexpr uint32_t kMaxAllIndices     = 50331648u; // 192 MiB * 4B indices
	static constexpr uint32_t kTerrainSlots      = NVR_OUTER_TERRAIN_SLOTS; // covers 37x37 (1369) + headroom
	static constexpr uint32_t kTerrainSlotVerts  = 1248u;     // 4 * 289 land + 81 water
	static constexpr uint32_t kTerrainSlotIdx    = 6528u;     // 4 * 1536 land + 384 water
	static constexpr uint32_t kGrassSlots        = NVR_OUTER_GRASS_SLOTS;   // covers 21x21 (441) + headroom
	static constexpr uint32_t kGrassSlotVerts    = 5120u;
	static constexpr uint32_t kGrassSlotIdx      = 8192u;
	static constexpr uint32_t kStaticMaxVerts    = kMaxAllVerts - kTerrainSlots * kTerrainSlotVerts - kGrassSlots * kGrassSlotVerts;
	static constexpr uint32_t kStaticMaxIndices  = kMaxAllIndices - kTerrainSlots * kTerrainSlotIdx - kGrassSlots * kGrassSlotIdx;
	static constexpr uint32_t kTerrainVertBase   = kStaticMaxVerts;
	static constexpr uint32_t kTerrainIdxBase    = kStaticMaxIndices;
	static constexpr uint32_t kGrassVertBase     = kTerrainVertBase + kTerrainSlots * kTerrainSlotVerts;
	static constexpr uint32_t kGrassIdxBase      = kTerrainIdxBase  + kTerrainSlots * kTerrainSlotIdx;
	static_assert(kStaticMaxVerts >= 4100000u, "OuterVertBuf static pool headroom >= 4.1M verts");
	static_assert(kGrassVertBase + kGrassSlots * kGrassSlotVerts <= kMaxAllVerts,   "OuterVertBuf partition fits 512 MB");
	static_assert(kGrassIdxBase  + kGrassSlots * kGrassSlotIdx   <= kMaxAllIndices, "OuterIdxBuf partition fits 192 MB");

	ExportedBuf    outerVertBuf;
	ExportedBuf    outerIdxBuf;
	uint32_t       outerVertCursor = 0;
	uint32_t       outerIdxCursor = 0;
	uint32_t       outerStaticCellLoads = 0;
	uint32_t       outerRmaosHits = 0;
	NvrEsm::WorldCatalog outerCatalog;
	std::unordered_map<std::string, OuterMeshEntry> outerMeshCache;
	std::unordered_map<std::string, OuterGrassMeshEntry> outerGrassCache;
};

inline void ResetOuterPartitions(AssetServerCtx& ctx) {
	ctx.outerVertCursor = 0;
	ctx.outerIdxCursor  = 0;
	ctx.outerStaticCellLoads = 0;
	ctx.outerRmaosHits = 0;
}

inline bool EnsureStaging(AssetServerCtx& ctx, VkDeviceSize needed) {
	if (ctx.staging.buffer && ctx.staging.size >= needed) return true;
	if (ctx.staging.buffer) {
		DestroyBuffer(ctx.vk, ctx.staging);
		ctx.staging = {};
	}
	VkDeviceSize allocSize = std::max<VkDeviceSize>(needed, 64ull << 20);
	return CreateBuffer(ctx.vk, allocSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, ctx.staging, false);
}

inline void DrainReleases(AssetServerCtx& ctx, bool forceWait) {
	if (ctx.deferredReleases.empty()) return;
	uint64_t completed = 0;
	if (!forceWait && ctx.getSemaphoreCounter)
		ctx.getSemaphoreCounter(ctx.vk.device, ctx.semDone, &completed);
	if (forceWait)
		vkDeviceWaitIdle(ctx.vk.device);

	for (size_t i = 0; i < ctx.deferredReleases.size(); ) {
		const ServerResource& r = ctx.deferredReleases[i];
		if (forceWait || completed >= r.timelineVal) {
			if (r.image)  vkDestroyImage(ctx.vk.device, r.image, nullptr);
			if (r.buffer) vkDestroyBuffer(ctx.vk.device, r.buffer, nullptr);
			if (r.memory) vkFreeMemory(ctx.vk.device, r.memory, nullptr);
			ctx.deferredReleases[i] = ctx.deferredReleases.back();
			ctx.deferredReleases.pop_back();
		} else {
			i++;
		}
	}
}

inline void PushCompletion(AssetServerCtx& ctx, const NvrAssetCompletion& c) {
	uint32_t h = ctx.shared->cmpHead;
	uint32_t next = (h + 1u) & NVR_ASSET_RING_MASK;
	while (next == ctx.shared->cmpTail) {
		if (WaitForSingleObject(ctx.parentProc, 1) == WAIT_OBJECT_0 || ctx.shared->quit) return;
	}
	ctx.shared->cmpRing[h] = c;
	MemoryBarrier();
	ctx.shared->cmpHead = next;
}

inline void HandlePing(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId  = req.reqId;
	c.op     = req.op;
	c.status = 0;
	strncpy_s(c.detail, sizeof(c.detail), ctx.vk.properties.deviceName, _TRUNCATE);
	PushCompletion(ctx, c);
}

inline void HandleListSuffixes(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId  = req.reqId;
	c.op     = req.op;
	c.status = 0;

	std::vector<std::string> suffixes;
	{
		const char* p = req.relPath;
		while (*p) {
			const char* sep = strchr(p, '|');
			std::string s = sep ? std::string(p, sep - p) : std::string(p);
			for (char& ch : s) ch = (char)std::tolower((unsigned char)ch);
			if (!s.empty()) suffixes.push_back(std::move(s));
			if (!sep) break;
			p = sep + 1;
		}
	}

	std::unordered_map<std::string, uint8_t> seen;
	size_t writePos = 0;
	const size_t cap = (ctx.bulkPtr && ctx.shared->bulkBytes > 1u) ? (size_t)ctx.shared->bulkBytes - 1u : 0u;
	uint32_t matchCount = 0;
	if (!suffixes.empty() && cap > 0u) {
		for (const auto& arc : ctx.fs.archives) {
			for (const auto& kv : arc->entries) {
				const std::string& path = kv.first;
				bool matched = false;
				for (const std::string& suf : suffixes) {
					if (path.size() >= suf.size() && path.compare(path.size() - suf.size(), suf.size(), suf) == 0) {
						matched = true;
						break;
					}
				}
				if (!matched || !seen.emplace(path, 1).second) continue;
				const size_t needed = path.size() + 1u;
				if (writePos + needed > cap) break;
				memcpy(ctx.bulkPtr + writePos, path.data(), path.size());
				writePos += path.size();
				ctx.bulkPtr[writePos++] = '\n';
				matchCount++;
			}
		}
		ctx.bulkPtr[writePos] = '\0';
	}
	c.bufferSize = writePos;
	snprintf(c.detail, sizeof(c.detail), "%u matches", matchCount);
	PushCompletion(ctx, c);
}

inline void CloseParentHandle(AssetServerCtx& ctx, HANDLE parentHandle) {
	if (parentHandle && ctx.parentProc)
		DuplicateHandle(ctx.parentProc, parentHandle, nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
}

inline void HandleLoadTextureBatch(AssetServerCtx& ctx, std::deque<NvrAssetRequest>& q) {
	struct BatchItem {
		NvrAssetRequest req = {};
		const char* srcTag = nullptr;
		std::vector<uint8_t> rawFile;
		NvrDds::ParsedDds dds = {};
		VkDeviceSize stagedOff = 0;
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		uint32_t memType = 0;
		VkDeviceSize allocSize = 0;
		HANDLE parentHandle = nullptr;
		VkBufferImageCopy copiesBase = {};
		uint32_t imgFlags = 0;
		bool valid = false;
	};

	constexpr size_t kMaxBatchCount = 64u;
	constexpr VkDeviceSize kMaxBatchStaging = 64ull * 1024ull * 1024ull;

	std::vector<BatchItem> items;
	items.reserve(kMaxBatchCount);
	VkDeviceSize totalStaging = 0;

	while (!q.empty() && items.size() < kMaxBatchCount) {
		const NvrAssetRequest req = q.front();
		std::vector<uint8_t> rawFile;
		const char* srcTag = nullptr;
		if (!ctx.fs.ReadAsset(req.relPath, (req.flags & NVR_ASSET_TEX_PREFER_LOOSE) != 0,
		                      (req.flags & NVR_ASSET_TEX_ALLOW_BSA) != 0, rawFile, &srcTag)) {
			q.pop_front();
			NvrAssetCompletion c = {};
			c.reqId = req.reqId; c.op = req.op; c.status = -2;
			strncpy_s(c.detail, sizeof(c.detail), "not found", _TRUNCATE);
			PushCompletion(ctx, c);
			continue;
		}
		NvrDds::ParsedDds dds;
		if (!NvrDds::Parse(rawFile, req.minMip, req.maxDim, dds) || !dds.dstPayloadBytes) {
			static uint32_t sBadDdsLogs = 0;
			if (sBadDdsLogs < 16u) {
				sBadDdsLogs++;
				Log("OuterRing/Texture unsupported or bad DDS: '%s'", req.relPath);
			}
			q.pop_front();
			NvrAssetCompletion c = {};
			c.reqId = req.reqId; c.op = req.op; c.status = -3;
			strncpy_s(c.detail, sizeof(c.detail), "unsupported or bad DDS", _TRUNCATE);
			PushCompletion(ctx, c);
			continue;
		}

		const VkDeviceSize alignedBytes = (dds.dstPayloadBytes + 255ull) & ~255ull;
		if (!items.empty() && totalStaging + alignedBytes > kMaxBatchStaging)
			break; // leave in q for next batch

		q.pop_front();
		BatchItem bi = {};
		bi.req       = req;
		bi.srcTag    = srcTag;
		bi.rawFile   = std::move(rawFile);
		// Re-anchor dds payload pointer after move (std::vector buffer is unchanged on move, but parse/pointer check is trivial)
		NvrDds::Parse(bi.rawFile, req.minMip, req.maxDim, bi.dds);
		bi.stagedOff = totalStaging;
		bi.valid     = true;
		totalStaging += alignedBytes;
		items.push_back(std::move(bi));
	}

	if (items.empty()) return;

	if (!EnsureStaging(ctx, totalStaging)) {
		for (const BatchItem& bi : items) {
			NvrAssetCompletion c = {};
			c.reqId = bi.req.reqId; c.op = bi.req.op; c.status = -4;
			strncpy_s(c.detail, sizeof(c.detail), "staging alloc failed", _TRUNCATE);
			PushCompletion(ctx, c);
		}
		return;
	}

	std::vector<VkImageMemoryBarrier> toDstBars;
	std::vector<VkImageMemoryBarrier> toReadBars;
	std::vector<size_t> readyIndices;
	toDstBars.reserve(items.size());
	toReadBars.reserve(items.size());
	readyIndices.reserve(items.size());

	for (size_t idx = 0; idx < items.size(); idx++) {
		BatchItem& bi = items[idx];
		NvrDds::CopyExpandedToStaging(bi.dds, (uint8_t*)ctx.staging.mapped + bi.stagedOff);
		// Re-parse isn't needed anymore; free source RAM early
		std::vector<uint8_t>().swap(bi.rawFile);
		bi.dds.payload = nullptr;

		NvrAssetCompletion failC = {};
		failC.reqId = bi.req.reqId;
		failC.op    = bi.req.op;

		const VkFormat baseFmt = (VkFormat)bi.dds.vkFormat;
		const VkFormat srgbFmt = bi.dds.allowSrgbView ? (VkFormat)NvrDds::PickVkSrgbCounterpart(bi.dds.vkFormat) : VK_FORMAT_UNDEFINED;
		VkFormat fmtList[2] = { baseFmt, srgbFmt };

		VkExternalMemoryImageCreateInfo extImgInfo = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
		extImgInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

		VkImageFormatListCreateInfo fmtListInfo = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, &extImgInfo };
		fmtListInfo.viewFormatCount = 2;
		fmtListInfo.pViewFormats    = fmtList;

		VkImageCreateInfo imgInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		imgInfo.pNext         = (srgbFmt != VK_FORMAT_UNDEFINED) ? (const void*)&fmtListInfo : (const void*)&extImgInfo;
		imgInfo.flags         = (srgbFmt != VK_FORMAT_UNDEFINED) ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0u;
		imgInfo.imageType     = VK_IMAGE_TYPE_2D;
		imgInfo.format        = baseFmt;
		imgInfo.extent        = { bi.dds.width, bi.dds.height, 1u };
		imgInfo.mipLevels     = bi.dds.mipLevels;
		imgInfo.arrayLayers   = 1u;
		imgInfo.samples       = VK_SAMPLE_COUNT_1_BIT;
		imgInfo.tiling        = VK_IMAGE_TILING_OPTIMAL;
		imgInfo.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		imgInfo.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
		imgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		bi.imgFlags           = imgInfo.flags;

		VkResult vr = vkCreateImage(ctx.vk.device, &imgInfo, nullptr, &bi.image);
		if (vr != VK_SUCCESS) {
			failC.status = -5; snprintf(failC.detail, sizeof(failC.detail), "vkCreateImage %d", (int)vr);
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}

		VkMemoryRequirements memReq = {};
		vkGetImageMemoryRequirements(ctx.vk.device, bi.image, &memReq);
		int32_t memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (memType < 0) memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, 0);
		if (memType < 0) {
			vkDestroyImage(ctx.vk.device, bi.image, nullptr); bi.image = VK_NULL_HANDLE;
			failC.status = -6; strncpy_s(failC.detail, sizeof(failC.detail), "no memory type", _TRUNCATE);
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}
		bi.memType   = (uint32_t)memType;
		bi.allocSize = memReq.size;

		VkExportMemoryAllocateInfo exportInfo = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO };
		exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
		VkMemoryDedicatedAllocateInfo dedicatedInfo = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &exportInfo };
		dedicatedInfo.image = bi.image;
		VkMemoryAllocateInfo allocInfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicatedInfo };
		allocInfo.allocationSize  = memReq.size;
		allocInfo.memoryTypeIndex = bi.memType;

		vr = vkAllocateMemory(ctx.vk.device, &allocInfo, nullptr, &bi.memory);
		if (vr != VK_SUCCESS) {
			vkDestroyImage(ctx.vk.device, bi.image, nullptr); bi.image = VK_NULL_HANDLE;
			failC.status = -7; snprintf(failC.detail, sizeof(failC.detail), "vkAllocateMemory %d", (int)vr);
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}
		vr = vkBindImageMemory(ctx.vk.device, bi.image, bi.memory, 0);
		if (vr != VK_SUCCESS) {
			vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
			vkDestroyImage(ctx.vk.device, bi.image, nullptr);
			bi.memory = VK_NULL_HANDLE; bi.image = VK_NULL_HANDLE;
			failC.status = -8; snprintf(failC.detail, sizeof(failC.detail), "vkBindImageMemory %d", (int)vr);
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}

		HANDLE localHandle = nullptr;
		VkMemoryGetWin32HandleInfoKHR getHandle = { VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR };
		getHandle.memory     = bi.memory;
		getHandle.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
		vr = ctx.getMemoryWin32Handle(ctx.vk.device, &getHandle, &localHandle);
		if (vr != VK_SUCCESS || !localHandle) {
			vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
			vkDestroyImage(ctx.vk.device, bi.image, nullptr);
			bi.memory = VK_NULL_HANDLE; bi.image = VK_NULL_HANDLE;
			failC.status = -9; snprintf(failC.detail, sizeof(failC.detail), "GetWin32Handle %d", (int)vr);
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}
		if (!DuplicateHandle(GetCurrentProcess(), localHandle, ctx.parentProc, &bi.parentHandle, 0, FALSE,
		                     DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) {
			vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
			vkDestroyImage(ctx.vk.device, bi.image, nullptr);
			bi.memory = VK_NULL_HANDLE; bi.image = VK_NULL_HANDLE;
			failC.status = -10; snprintf(failC.detail, sizeof(failC.detail), "DuplicateHandle err %lu", GetLastError());
			PushCompletion(ctx, failC); bi.valid = false; continue;
		}

		VkImageMemoryBarrier toDst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		toDst.srcAccessMask    = 0;
		toDst.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
		toDst.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
		toDst.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		toDst.image            = bi.image;
		toDst.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, bi.dds.mipLevels, 0, 1 };
		toDstBars.push_back(toDst);

		VkImageMemoryBarrier toRead = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		toRead.srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
		toRead.dstAccessMask    = 0;
		toRead.oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		toRead.newLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		toRead.image            = bi.image;
		toRead.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, bi.dds.mipLevels, 0, 1 };
		toReadBars.push_back(toRead);

		readyIndices.push_back(idx);
	}

	if (readyIndices.empty()) return;

	vkResetFences(ctx.vk.device, 1, &ctx.cmdFence);
	vkResetCommandBuffer(ctx.cmdBuf, 0);
	VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(ctx.cmdBuf, &cbi);

	vkCmdPipelineBarrier(ctx.cmdBuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, nullptr, 0, nullptr, (uint32_t)toDstBars.size(), toDstBars.data());

	std::vector<VkBufferImageCopy> copies;
	for (size_t idx : readyIndices) {
		const BatchItem& bi = items[idx];
		copies.resize(bi.dds.mipLevels);
		for (uint32_t m = 0; m < bi.dds.mipLevels; m++) {
			copies[m] = {};
			copies[m].bufferOffset     = bi.stagedOff + bi.dds.mips[m].dstOffset;
			copies[m].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1 };
			copies[m].imageExtent      = { bi.dds.mips[m].width, bi.dds.mips[m].height, 1 };
		}
		vkCmdCopyBufferToImage(ctx.cmdBuf, ctx.staging.buffer, bi.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			(uint32_t)copies.size(), copies.data());
	}

	vkCmdPipelineBarrier(ctx.cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		0, 0, nullptr, 0, nullptr, (uint32_t)toReadBars.size(), toReadBars.data());

	vkEndCommandBuffer(ctx.cmdBuf);

	const uint64_t signalVal = ++ctx.nextTimeline;
	VkTimelineSemaphoreSubmitInfo tsInfo = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
	tsInfo.signalSemaphoreValueCount = 1;
	tsInfo.pSignalSemaphoreValues    = &signalVal;

	VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tsInfo };
	si.commandBufferCount   = 1;
	si.pCommandBuffers      = &ctx.cmdBuf;
	si.signalSemaphoreCount = 1;
	si.pSignalSemaphores    = &ctx.semDone;

	VkResult vr = vkQueueSubmit(ctx.queue, 1, &si, ctx.cmdFence);
	if (vr != VK_SUCCESS) {
		for (size_t idx : readyIndices) {
			BatchItem& bi = items[idx];
			CloseParentHandle(ctx, bi.parentHandle);
			vkFreeMemory(ctx.vk.device, bi.memory, nullptr);
			vkDestroyImage(ctx.vk.device, bi.image, nullptr);
			NvrAssetCompletion c = {};
			c.reqId = bi.req.reqId; c.op = bi.req.op; c.status = -11;
			snprintf(c.detail, sizeof(c.detail), "vkQueueSubmit %d", (int)vr);
			PushCompletion(ctx, c);
		}
		return;
	}
	vkWaitForFences(ctx.vk.device, 1, &ctx.cmdFence, VK_TRUE, UINT64_MAX);

	for (size_t idx : readyIndices) {
		const BatchItem& bi = items[idx];
		const uint64_t resId = ctx.nextResourceId++;
		ctx.resources.emplace(resId, ServerResource { bi.image, VK_NULL_HANDLE, bi.memory, signalVal });

		NvrAssetCompletion c = {};
		c.reqId           = bi.req.reqId;
		c.op              = bi.req.op;
		c.status          = 0;
		c.resourceId      = resId;
		c.timelineVal     = signalVal;
		c.handleToParent  = (uint64_t)(uintptr_t)bi.parentHandle;
		c.vkFormat        = bi.dds.vkFormat;
		c.width           = bi.dds.width;
		c.height          = bi.dds.height;
		c.mipLevels       = bi.dds.mipLevels;
		c.usage           = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		c.flags           = bi.imgFlags;
		c.layout          = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		c.memoryTypeIndex = bi.memType;
		c.allocationSize  = bi.allocSize;
		c.dedicated       = 1u;
		c.allowSrgbView   = bi.dds.allowSrgbView ? 1u : 0u;
		strncpy_s(c.detail, sizeof(c.detail), bi.srcTag ? bi.srcTag : "", _TRUNCATE);
		PushCompletion(ctx, c);
	}
}

inline bool CreateExportableBuffer(
	AssetServerCtx& ctx, VkDeviceSize bytes, VkBufferUsageFlags usage, bool useBda,
	VkBuffer& outBuf, VkDeviceMemory& outMem, uint32_t& outMemType, VkDeviceSize& outAllocSize, HANDLE& outParentHandle, char* errBuf, size_t errCap)
{
	outBuf = VK_NULL_HANDLE; outMem = VK_NULL_HANDLE; outParentHandle = nullptr;
	VkBufferUsageFlags finalUsage = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (useBda && ctx.vk.hasBda) finalUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

	VkExternalMemoryBufferCreateInfo extBufInfo = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO };
	extBufInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

	VkBufferCreateInfo bufInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &extBufInfo };
	bufInfo.size        = bytes;
	bufInfo.usage       = finalUsage;
	bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	VkResult vr = vkCreateBuffer(ctx.vk.device, &bufInfo, nullptr, &outBuf);
	if (vr != VK_SUCCESS) { snprintf(errBuf, errCap, "vkCreateBuffer %d", (int)vr); return false; }

	VkMemoryRequirements memReq = {};
	vkGetBufferMemoryRequirements(ctx.vk.device, outBuf, &memReq);
	int32_t memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (memType < 0) memType = FindMemoryType(ctx.vk, memReq.memoryTypeBits, 0);
	if (memType < 0) {
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "no memory type");
		return false;
	}

	VkExportMemoryAllocateInfo exportInfo = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO };
	exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

	VkMemoryDedicatedAllocateInfo dedicatedInfo = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &exportInfo };
	dedicatedInfo.buffer = outBuf;

	VkMemoryAllocateFlagsInfo bdaFlags = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &dedicatedInfo };
	bdaFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

	VkMemoryAllocateInfo allocInfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	allocInfo.pNext           = (useBda && ctx.vk.hasBda) ? (const void*)&bdaFlags : (const void*)&dedicatedInfo;
	allocInfo.allocationSize  = memReq.size;
	allocInfo.memoryTypeIndex = (uint32_t)memType;

	vr = vkAllocateMemory(ctx.vk.device, &allocInfo, nullptr, &outMem);
	if (vr != VK_SUCCESS) {
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "vkAllocateMemory %d", (int)vr);
		return false;
	}
	vr = vkBindBufferMemory(ctx.vk.device, outBuf, outMem, 0);
	if (vr != VK_SUCCESS) {
		vkFreeMemory(ctx.vk.device, outMem, nullptr); outMem = VK_NULL_HANDLE;
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "vkBindBufferMemory %d", (int)vr);
		return false;
	}

	HANDLE localHandle = nullptr;
	VkMemoryGetWin32HandleInfoKHR getHandle = { VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR };
	getHandle.memory     = outMem;
	getHandle.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
	vr = ctx.getMemoryWin32Handle(ctx.vk.device, &getHandle, &localHandle);
	if (vr != VK_SUCCESS || !localHandle) {
		vkFreeMemory(ctx.vk.device, outMem, nullptr); outMem = VK_NULL_HANDLE;
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "GetWin32Handle %d", (int)vr);
		return false;
	}
	if (!DuplicateHandle(GetCurrentProcess(), localHandle, ctx.parentProc, &outParentHandle, 0, FALSE,
	                     DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) {
		vkFreeMemory(ctx.vk.device, outMem, nullptr); outMem = VK_NULL_HANDLE;
		vkDestroyBuffer(ctx.vk.device, outBuf, nullptr); outBuf = VK_NULL_HANDLE;
		snprintf(errBuf, errCap, "DuplicateHandle err %lu", GetLastError());
		return false;
	}

	outMemType   = (uint32_t)memType;
	outAllocSize = memReq.size;
	return true;
}

inline bool DuplicateExportedMemoryHandle(AssetServerCtx& ctx, VkDeviceMemory mem, HANDLE& outParentHandle, char* errBuf, size_t errCap) {
	outParentHandle = nullptr;
	HANDLE localHandle = nullptr;
	VkMemoryGetWin32HandleInfoKHR getHandle = { VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR };
	getHandle.memory     = mem;
	getHandle.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
	VkResult vr = ctx.getMemoryWin32Handle(ctx.vk.device, &getHandle, &localHandle);
	if (vr != VK_SUCCESS || !localHandle) { snprintf(errBuf, errCap, "GetWin32Handle %d", (int)vr); return false; }
	if (!DuplicateHandle(GetCurrentProcess(), localHandle, ctx.parentProc, &outParentHandle, 0, FALSE,
	                     DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) {
		snprintf(errBuf, errCap, "DuplicateHandle err %lu", GetLastError());
		return false;
	}
	return true;
}

inline void DestroyOuterBuffers(AssetServerCtx& ctx) {
	if (ctx.outerVertBuf.buffer) vkDestroyBuffer(ctx.vk.device, ctx.outerVertBuf.buffer, nullptr);
	if (ctx.outerVertBuf.memory) vkFreeMemory(ctx.vk.device, ctx.outerVertBuf.memory, nullptr);
	if (ctx.outerIdxBuf.buffer)  vkDestroyBuffer(ctx.vk.device, ctx.outerIdxBuf.buffer, nullptr);
	if (ctx.outerIdxBuf.memory)  vkFreeMemory(ctx.vk.device, ctx.outerIdxBuf.memory, nullptr);
	ctx.outerVertBuf = {};
	ctx.outerIdxBuf  = {};
	ResetOuterPartitions(ctx);
	ctx.outerMeshCache.clear();
	ctx.outerGrassCache.clear();
}

inline void HandleUploadBuffer(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	const uint64_t bulkOffset = req.resourceId;
	const uint64_t bytes = req.size;
	if (!bytes || !ctx.bulkPtr || bulkOffset + bytes > ctx.shared->bulkBytes || !EnsureStaging(ctx, bytes)) {
		c.status = -2;
		strncpy_s(c.detail, sizeof(c.detail), "bad bulk buffer range", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	memcpy(ctx.staging.mapped, ctx.bulkPtr + bulkOffset, (size_t)bytes);

	const bool useBda = (req.extra & 1u) != 0;
	VkBufferUsageFlags usage = (VkBufferUsageFlags)req.flags | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	uint32_t memType = 0;
	VkDeviceSize allocSize = 0;
	HANDLE parentHandle = nullptr;
	if (!CreateExportableBuffer(ctx, bytes, usage, useBda, buffer, memory, memType, allocSize, parentHandle, c.detail, sizeof(c.detail))) {
		c.status = -3;
		PushCompletion(ctx, c);
		return;
	}

	vkResetFences(ctx.vk.device, 1, &ctx.cmdFence);
	vkResetCommandBuffer(ctx.cmdBuf, 0);
	VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(ctx.cmdBuf, &bi);

	VkBufferCopy region = { 0, 0, bytes };
	vkCmdCopyBuffer(ctx.cmdBuf, ctx.staging.buffer, buffer, 1, &region);

	VkBufferMemoryBarrier bar = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
	bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	bar.dstAccessMask = 0;
	bar.buffer        = buffer;
	bar.offset        = 0;
	bar.size          = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(ctx.cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		0, 0, nullptr, 1, &bar, 0, nullptr);

	vkEndCommandBuffer(ctx.cmdBuf);

	const uint64_t signalVal = ++ctx.nextTimeline;
	VkTimelineSemaphoreSubmitInfo tsInfo = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
	tsInfo.signalSemaphoreValueCount = 1;
	tsInfo.pSignalSemaphoreValues    = &signalVal;

	VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tsInfo };
	si.commandBufferCount   = 1;
	si.pCommandBuffers      = &ctx.cmdBuf;
	si.signalSemaphoreCount = 1;
	si.pSignalSemaphores    = &ctx.semDone;

	VkResult vr = vkQueueSubmit(ctx.queue, 1, &si, ctx.cmdFence);
	if (vr != VK_SUCCESS) {
		CloseParentHandle(ctx, parentHandle);
		vkFreeMemory(ctx.vk.device, memory, nullptr);
		vkDestroyBuffer(ctx.vk.device, buffer, nullptr);
		c.status = -9;
		snprintf(c.detail, sizeof(c.detail), "vkQueueSubmit %d", (int)vr);
		PushCompletion(ctx, c);
		return;
	}
	vkWaitForFences(ctx.vk.device, 1, &ctx.cmdFence, VK_TRUE, UINT64_MAX);

	const uint64_t resId = ctx.nextResourceId++;
	ctx.resources.emplace(resId, ServerResource { VK_NULL_HANDLE, buffer, memory, signalVal });

	c.status          = 0;
	c.resourceId      = resId;
	c.timelineVal     = signalVal;
	c.handleToParent  = (uint64_t)(uintptr_t)parentHandle;
	c.usage           = usage | (useBda && ctx.vk.hasBda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0u);
	c.memoryTypeIndex = memType;
	c.allocationSize  = allocSize;
	c.bufferSize      = bytes;
	c.dedicated       = 1u;
	c.deviceAddress   = (useBda && ctx.vk.hasBda) ? 1u : 0u;
	PushCompletion(ctx, c);
}

inline void HandleInitOuterBuffers(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	const uint64_t kVertBytes = 512ull * 1024ull * 1024ull; // 8,388,608 * 64B GpuWorldVertex (64-bit VRAM)
	const uint64_t kIdxBytes  = 192ull * 1024ull * 1024ull; // 50,331,648 * 4B uint32 indices (64-bit VRAM)

	if (req.extra == 0u) {
		vkDeviceWaitIdle(ctx.vk.device);
		DestroyOuterBuffers(ctx);

		HANDLE vh = nullptr;
		const VkBufferUsageFlags vUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (!CreateExportableBuffer(ctx, kVertBytes, vUsage, false, ctx.outerVertBuf.buffer, ctx.outerVertBuf.memory,
		                            ctx.outerVertBuf.memTypeIndex, ctx.outerVertBuf.allocSize, vh, c.detail, sizeof(c.detail))) {
			c.status = -2;
			PushCompletion(ctx, c);
			return;
		}
		ctx.outerVertBuf.usage = vUsage;
		ctx.outerVertBuf.size  = kVertBytes;

		c.status          = 0;
		c.handleToParent  = (uint64_t)(uintptr_t)vh;
		c.usage           = ctx.outerVertBuf.usage;
		c.memoryTypeIndex = ctx.outerVertBuf.memTypeIndex;
		c.allocationSize  = ctx.outerVertBuf.allocSize;
		c.bufferSize      = ctx.outerVertBuf.size;
		c.dedicated       = 1u;
		PushCompletion(ctx, c);
		return;
	}

	if (ctx.outerIdxBuf.buffer || ctx.outerIdxBuf.memory) {
		vkDeviceWaitIdle(ctx.vk.device);
		if (ctx.outerIdxBuf.buffer) vkDestroyBuffer(ctx.vk.device, ctx.outerIdxBuf.buffer, nullptr);
		if (ctx.outerIdxBuf.memory) vkFreeMemory(ctx.vk.device, ctx.outerIdxBuf.memory, nullptr);
		ctx.outerIdxBuf = {};
	}

	HANDLE ih = nullptr;
	const VkBufferUsageFlags iUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (!CreateExportableBuffer(ctx, kIdxBytes, iUsage, false, ctx.outerIdxBuf.buffer, ctx.outerIdxBuf.memory,
	                            ctx.outerIdxBuf.memTypeIndex, ctx.outerIdxBuf.allocSize, ih, c.detail, sizeof(c.detail))) {
		c.status = -3;
		PushCompletion(ctx, c);
		return;
	}
	ctx.outerIdxBuf.usage = iUsage;
	ctx.outerIdxBuf.size  = kIdxBytes;

	c.status          = 0;
	c.handleToParent  = (uint64_t)(uintptr_t)ih;
	c.usage           = ctx.outerIdxBuf.usage;
	c.memoryTypeIndex = ctx.outerIdxBuf.memTypeIndex;
	c.allocationSize  = ctx.outerIdxBuf.allocSize;
	c.bufferSize      = ctx.outerIdxBuf.size;
	c.dedicated       = 1u;
	PushCompletion(ctx, c);
}

inline void HandleScanWorld(AssetServerCtx& ctx, const NvrAssetRequest& req) {
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	std::vector<std::string> plugins;
	if (ctx.bulkPtr && req.size > 0 && req.size <= ctx.shared->bulkBytes) {
		const char* p = reinterpret_cast<const char*>(ctx.bulkPtr);
		const size_t n = (size_t)req.size;
		size_t start = 0;
		for (size_t i = 0; i <= n; i++) {
			if (i == n || p[i] == '\n' || p[i] == '\0') {
				if (i > start) plugins.emplace_back(p + start, i - start);
				start = i + 1;
			}
		}
	}
	if (plugins.empty() || !req.relPath[0]) {
		c.status = -2;
		strncpy_s(c.detail, sizeof(c.detail), "missing plugin list or worldFile", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}

	ctx.outerMeshCache.clear();
	ctx.outerGrassCache.clear();
	ResetOuterPartitions(ctx);

	if (!ctx.outerCatalog.Scan(ctx.shared->dataDir, plugins, req.relPath, req.extra)) {
		c.status = -3;
		strncpy_s(c.detail, sizeof(c.detail), "world scan failed", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	c.status = 0;
	snprintf(c.detail, sizeof(c.detail), "cells=%u refs=%u stat=%u scol=%u land=%u ltex=%u water=%u",
		(unsigned)ctx.outerCatalog.cells.size(), ctx.outerCatalog.refCount,
		ctx.outerCatalog.statCount, ctx.outerCatalog.scolCount,
		ctx.outerCatalog.landCount, (unsigned)ctx.outerCatalog.ltexTextures.size(),
		(unsigned)ctx.outerCatalog.cellWater.size());
	Log("OuterRing world scan (%s %06X): %s", req.relPath, req.extra, c.detail);
	PushCompletion(ctx, c);
}

inline std::string FindRmaosTex(const NvrBsa::AssetFilesystem& fs, const std::string& diffTex) {
	if (diffTex.size() <= 13 || diffTex.compare(0, 9, "textures\\") != 0 ||
		diffTex.compare(diffTex.size() - 4, 4, ".dds") != 0)
		return {};
	const std::string stem = diffTex.substr(9, diffTex.size() - 13);
	auto tryStem = [&](const std::string& s) -> std::string {
		const std::string pbrCand = "textures\\pbr\\" + s + "_rmaos.dds";
		if (fs.AssetExists(pbrCand)) return pbrCand;
		const std::string flatCand = "textures\\" + s + "_rmaos.dds";
		if (fs.AssetExists(flatCand)) return flatCand;
		return {};
	};
	std::string found = tryStem(stem);
	if (!found.empty()) return found;
	if (stem.size() > 2 && stem.compare(stem.size() - 2, 2, "_d") == 0)
		return tryStem(stem.substr(0, stem.size() - 2));
	return {};
}

inline void HandleLoadOuterCell(AssetServerCtx& ctx, const NvrAssetRequest& req, int mode) {
	// mode: 0 = static/tree objects, 1 = splat terrain quads, 2 = batched distant grass chunks
	NvrAssetCompletion c = {};
	c.reqId = req.reqId;
	c.op    = req.op;

	const int32_t cx = (int32_t)req.minMip;
	const int32_t cy = (int32_t)req.maxDim;
	if (!ctx.outerCatalog.ready || !ctx.outerVertBuf.buffer || !ctx.outerIdxBuf.buffer) {
		c.status = -2;
		strncpy_s(c.detail, sizeof(c.detail), "outer catalog/buffers not ready", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	if (mode == 1 && req.flags >= AssetServerCtx::kTerrainSlots) {
		c.status = -5;
		strncpy_s(c.detail, sizeof(c.detail), "invalid terrain slot", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}
	if (mode == 2 && req.flags >= AssetServerCtx::kGrassSlots) {
		c.status = -5;
		strncpy_s(c.detail, sizeof(c.detail), "invalid grass slot", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}

	uint32_t batchVertStart = 0;
	uint32_t batchIdxStart  = 0;
	std::vector<NvrGpuWorldVertex> newVerts;
	std::vector<uint32_t>          newIndices;

	std::vector<NvrOuterSubmeshInst> insts;
	std::vector<std::string> texPaths;
	std::unordered_map<std::string, uint32_t> texIndexMap;
	auto internTex = [&](const std::string& p) -> uint32_t {
		if (p.empty()) return 0xFFFFFFFFu;
		auto it = texIndexMap.find(p);
		if (it != texIndexMap.end()) return it->second;
		const uint32_t idx = (uint32_t)texPaths.size();
		texPaths.push_back(p);
		texIndexMap.emplace(p, idx);
		return idx;
	};

	if (mode == 0) {
	const float minBoundRad = (float)req.extra;
	batchVertStart = ctx.outerVertCursor;
	batchIdxStart  = ctx.outerIdxCursor;
	auto cit = ctx.outerCatalog.cells.find(NvrEsm::WorldCatalog::CellKey(cx, cy));
	if (cit != ctx.outerCatalog.cells.end()) {
		std::vector<uint8_t> nifBytes;
		std::vector<NvrNif::ParsedSubmesh> parsed;
		for (const NvrEsm::OuterPlacement& pl : cit->second) {
			AssetServerCtx::OuterMeshEntry& entry = ctx.outerMeshCache[pl.nifPath];
			if (!entry.tried) {
				if (pl.nifPath.compare(0, 4, "spt:") == 0) {
					auto sit = ctx.outerCatalog.sptDefs.find(pl.nifPath);
					if (sit == ctx.outerCatalog.sptDefs.end()) {
						entry.tried = true;
					} else {
						const NvrEsm::SptDef& sd = sit->second;
						std::string texPath;
						if (!sd.billboardTex.empty() && ctx.fs.AssetExists(sd.billboardTex))
							texPath = sd.billboardTex;
						else if (!sd.fallbackTex.empty() && ctx.fs.AssetExists(sd.fallbackTex))
							texPath = sd.fallbackTex;
						if (texPath.empty()) {
							entry.tried = true;
						} else {
							const float halfW = sd.width * 0.5f;
							const float H = sd.height;
							const uint32_t needV = sd.isBush ? 16u : 12u;
							const uint32_t needI = sd.isBush ? 24u : 18u;
							if (ctx.outerVertCursor + needV > AssetServerCtx::kStaticMaxVerts ||
							    ctx.outerIdxCursor + needI > AssetServerCtx::kStaticMaxIndices) {
								static uint32_t sSptWarn = 0;
								if (sSptWarn < 8u) {
									sSptWarn++;
									Log("OuterRing static pool full (%u/%u v, %u/%u i), skipping %s",
										ctx.outerVertCursor, AssetServerCtx::kStaticMaxVerts,
										ctx.outerIdxCursor, AssetServerCtx::kStaticMaxIndices,
										pl.nifPath.c_str());
								}
								continue;
							}
							entry.tried = true;
							static uint32_t sSptLogs = 0;
							if (sSptLogs < 8u) {
								sSptLogs++;
								Log("OuterRing SPT mesh '%s' -> '%s' (w=%.0f h=%.0f bush=%d)",
									pl.nifPath.c_str(), texPath.c_str(), sd.width, sd.height, sd.isBush ? 1 : 0);
							}

							AssetServerCtx::CachedSubmesh cs = {};
							cs.vertexOffset = (int32_t)ctx.outerVertCursor;
							cs.firstIndex   = ctx.outerIdxCursor;
							cs.indexCount   = needI;
							cs.nifShapeIdx  = -1;
							// matClass=2 | TWO_SIDED | ALPHA_TEST | HAS_SUN | NO_HIGHLIGHT | IS_EXTERIOR
							cs.flags        = (2u << 8u) | 0x0001u | 0x0002u | 0x0008u | 0x0080u | 0x2000u;
							cs.bmin[0]      = -halfW * 1.15f; cs.bmin[1] = -halfW * 1.15f; cs.bmin[2] = -2.0f;
							cs.bmax[0]      =  halfW * 1.15f; cs.bmax[1] =  halfW * 1.15f; cs.bmax[2] = H + 2.0f;
							cs.specPower    = 8.0f;
							cs.alphaRef     = 0.38f;
							cs.diffuseTex   = texPath;

							const float invHalfW = 1.0f / (std::max)(halfW, 1.0f);
							auto makeVert = [invHalfW](float px, float py, float pz, float u, float vCoord) {
								NvrGpuWorldVertex v = {};
								v.posU[0] = px; v.posU[1] = py; v.posU[2] = pz; v.posU[3] = u;
								float nx = (px * invHalfW) * 0.35f, ny = (py * invHalfW) * 0.35f, nz = 0.92f;
								const float len = sqrtf(nx * nx + ny * ny + nz * nz);
								if (len > 1.0e-5f) { nx /= len; ny /= len; nz /= len; }
								v.normV[0] = nx; v.normV[1] = ny; v.normV[2] = nz; v.normV[3] = vCoord;
								v.tanSign[0] = 1.0f; v.tanSign[1] = 0.0f; v.tanSign[2] = 0.0f; v.tanSign[3] = 0.0f;
								v.extra[0] = 0xFFFFFFFFu;
								return v;
							};

							static const float kAngs[3] = { 0.0f, 1.04719755f, 2.09439510f }; // 0, 60, 120 deg
							uint32_t vBase = 0;
							for (int p = 0; p < 3; p++) {
								const float ca = cosf(kAngs[p]), sa = sinf(kAngs[p]);
								const float x0 = -ca * halfW, y0 = -sa * halfW;
								const float x1 =  ca * halfW, y1 =  sa * halfW;
								const float tx0 = x0 * 1.14f, ty0 = y0 * 1.14f;
								const float tx1 = x1 * 1.14f, ty1 = y1 * 1.14f;
								newVerts.push_back(makeVert(x0,  y0,  0.0f, 0.0f, 1.0f));
								newVerts.push_back(makeVert(x1,  y1,  0.0f, 1.0f, 1.0f));
								newVerts.push_back(makeVert(tx1, ty1, H,    1.0f, 0.0f));
								newVerts.push_back(makeVert(tx0, ty0, H,    0.0f, 0.0f));
								newIndices.push_back(vBase + 0u); newIndices.push_back(vBase + 1u); newIndices.push_back(vBase + 2u);
								newIndices.push_back(vBase + 0u); newIndices.push_back(vBase + 2u); newIndices.push_back(vBase + 3u);
								vBase += 4u;
							}
							if (sd.isBush) {
								// 32-deg angled crown quad fills aerial silhouette when flying above bushes
								const float zc = H * 0.35f;
								const float dz = H * 0.28f;
								const float cw = halfW * 0.85f;
								newVerts.push_back(makeVert(-cw, -cw, zc - dz, 0.0f, 1.0f));
								newVerts.push_back(makeVert( cw, -cw, zc - dz, 1.0f, 1.0f));
								newVerts.push_back(makeVert( cw,  cw, zc + dz, 1.0f, 0.0f));
								newVerts.push_back(makeVert(-cw,  cw, zc + dz, 0.0f, 0.0f));
								newIndices.push_back(vBase + 0u); newIndices.push_back(vBase + 1u); newIndices.push_back(vBase + 2u);
								newIndices.push_back(vBase + 0u); newIndices.push_back(vBase + 2u); newIndices.push_back(vBase + 3u);
							}
							ctx.outerVertCursor += needV;
							ctx.outerIdxCursor  += needI;
							entry.subs.push_back(std::move(cs));
						}
					}
				} else if (ctx.fs.ReadAsset(pl.nifPath.c_str(), true, true, nifBytes) && NvrNif::ExtractStatic(nifBytes, parsed)) {
					uint32_t needV = 0, needI = 0;
					for (const NvrNif::ParsedSubmesh& ps : parsed) {
						needV += (uint32_t)ps.vertices.size();
						needI += (uint32_t)ps.indices.size();
					}
					if (ctx.outerVertCursor + needV > AssetServerCtx::kStaticMaxVerts ||
					    ctx.outerIdxCursor + needI > AssetServerCtx::kStaticMaxIndices) {
						static uint32_t sWarnCount = 0;
						if (sWarnCount < 16u) {
							sWarnCount++;
							Log("OuterRing static pool full (%u/%u v, %u/%u i), skipping %s (need +%uv +%ui)",
								ctx.outerVertCursor, AssetServerCtx::kStaticMaxVerts,
								ctx.outerIdxCursor, AssetServerCtx::kStaticMaxIndices,
								pl.nifPath.c_str(), needV, needI);
						}
						continue; // Do NOT mark entry.tried = true on allocation failure
					}
					entry.tried = true;
					for (const NvrNif::ParsedSubmesh& ps : parsed) {
						const uint32_t nv = (uint32_t)ps.vertices.size();
						const uint32_t ni = (uint32_t)ps.indices.size();
						if (!nv || !ni) continue;

						AssetServerCtx::CachedSubmesh cs = {};
						cs.vertexOffset = (int32_t)ctx.outerVertCursor;
						cs.firstIndex   = ctx.outerIdxCursor;
						cs.indexCount   = ni;
						cs.flags        = ps.flags;
						memcpy(cs.bmin, ps.bmin, 12);
						memcpy(cs.bmax, ps.bmax, 12);
						memcpy(cs.emit, ps.emit, 12);
						cs.specPower    = ps.specPower;
						cs.alphaRef     = ps.alphaRef;
						cs.envMapScale  = ps.envMapScale;
						cs.nifShapeIdx  = ps.nifShapeIdx;
						cs.nodeName     = ps.nodeName;
						cs.diffuseTex   = ps.diffuseTex;
						cs.normalTex    = ps.normalTex;
						cs.glowTex      = ps.glowTex;
						cs.envMaskTex   = ps.envMaskTex;
						cs.rmaosTex     = FindRmaosTex(ctx.fs, cs.diffuseTex);
						if (!cs.rmaosTex.empty()) ctx.outerRmaosHits++;

						newVerts.insert(newVerts.end(), ps.vertices.begin(), ps.vertices.end());
						newIndices.insert(newIndices.end(), ps.indices.begin(), ps.indices.end());
						ctx.outerVertCursor += nv;
						ctx.outerIdxCursor  += ni;
						entry.subs.push_back(std::move(cs));
					}
				} else {
					entry.tried = true; // missing/unparseable NIF
				}
			}

			const std::vector<NvrEsm::AltTex>* altList = nullptr;
			if (pl.baseFid) {
				auto ait = ctx.outerCatalog.formAltTex.find(pl.baseFid);
				if (ait != ctx.outerCatalog.formAltTex.end() && !ait->second.empty())
					altList = &ait->second;
			}
			for (size_t subIdx = 0; subIdx < entry.subs.size(); subIdx++) {
				const AssetServerCtx::CachedSubmesh& cs = entry.subs[subIdx];
				if (minBoundRad > 0.0f && !pl.isWater) {
					const float dx = cs.bmax[0] - cs.bmin[0];
					const float dy = cs.bmax[1] - cs.bmin[1];
					const float dz = cs.bmax[2] - cs.bmin[2];
					const float rad = 0.5f * pl.scale * sqrtf(dx * dx + dy * dy + dz * dz);
					if (rad < minBoundRad) continue;
				}
				std::string useDiff    = cs.diffuseTex;
				std::string useNorm    = cs.normalTex;
				std::string useGlow    = cs.glowTex;
				std::string useEnvMask = cs.envMaskTex;
				std::string useRmaos   = cs.rmaosTex;
				uint32_t useFlags      = cs.flags;
				if (altList) {
					const NvrEsm::AltTex* matched = nullptr;
					for (const NvrEsm::AltTex& at : *altList) {
						if (at.index3D >= 0 && at.index3D == cs.nifShapeIdx && !at.nodeNameLow.empty() && at.nodeNameLow == cs.nodeName) {
							matched = &at;
							break;
						}
					}
					if (!matched) {
						for (const NvrEsm::AltTex& at : *altList) {
							if (!at.nodeNameLow.empty() && at.nodeNameLow == cs.nodeName) {
								matched = &at;
								break;
							}
						}
					}
					if (!matched && cs.nifShapeIdx >= 0) {
						for (const NvrEsm::AltTex& at : *altList) {
							if (at.index3D >= 0 && at.index3D == cs.nifShapeIdx) {
								matched = &at;
								break;
							}
						}
					}
					if (!matched) {
						for (const NvrEsm::AltTex& at : *altList) {
							if (at.index3D == (int32_t)subIdx) {
								matched = &at;
								break;
							}
						}
					}
					if (!matched && entry.subs.size() == 1u && altList->size() == 1u)
						matched = &(*altList)[0];
					if (matched) {
						auto tit = ctx.outerCatalog.txstMap.find(matched->txstFid);
						if (tit != ctx.outerCatalog.txstMap.end() && !tit->second.diff.empty()) {
							useDiff = tit->second.diff;
							if (!tit->second.norm.empty()) useNorm = tit->second.norm;
							if (!tit->second.glow.empty()) {
								useGlow = tit->second.glow;
								useFlags |= NvrNif::kGwFlagHasGlow;
							}
							if (!tit->second.envMask.empty()) useEnvMask = tit->second.envMask;
							useRmaos = FindRmaosTex(ctx.fs, useDiff);
						}
					}
				}
				NvrOuterSubmeshInst oi = {};
				oi.firstIndex    = cs.firstIndex;
				oi.indexCount    = cs.indexCount;
				oi.vertexOffset  = cs.vertexOffset;
				oi.flags         = useFlags;
				oi.pos[0]        = pl.pos[0]; oi.pos[1] = pl.pos[1]; oi.pos[2] = pl.pos[2];
				oi.rot[0]        = pl.rot[0]; oi.rot[1] = pl.rot[1]; oi.rot[2] = pl.rot[2];
				oi.scale         = pl.scale;
				oi.alphaRef      = cs.alphaRef;
				memcpy(oi.bmin, cs.bmin, 12);
				memcpy(oi.bmax, cs.bmax, 12);
				memcpy(oi.emit, cs.emit, 12);
				oi.specPower     = cs.specPower;
				oi.diffTexIdx    = internTex(useDiff);
				oi.normTexIdx    = internTex(useNorm);
				oi.glowTexIdx    = internTex(useGlow);
				oi.refFid         = pl.refFid;
				oi.xespParentFid  = pl.xespParentFid;
				oi.xespFlags      = (pl.xespFlags & 0x1Fu)
				                  | (pl.isTree ? 0x80u : 0u)
				                  | (pl.isBush ? 0x40u : 0u)
				                  | (pl.isSpt  ? 0x20u : 0u);
				oi.extraTexIdx[0] = internTex(useRmaos);
				oi.extraTexIdx[1] = internTex(useEnvMask);
				for (int e = 2; e < 5; e++) oi.extraTexIdx[e] = 0xFFFFFFFFu;
				oi.envMapScale    = cs.envMapScale;
				if (pl.isWater) {
					float shallowRgb[3] = {}, deepRgb[3] = {};
					ctx.outerCatalog.ResolveWaterColors(pl.waterFid, shallowRgb, deepRgb);
					oi.flags       = (1u << 8u) | 0x00080000u | 0x0008u | 0x0004u | 0x2000u | 0x1000u;
					oi.emit[0]     = deepRgb[0];
					oi.emit[1]     = deepRgb[1];
					oi.emit[2]     = deepRgb[2];
					oi.diffTexIdx  = internTex("textures\\water\\water_nrm.dds");
					oi.normTexIdx  = oi.diffTexIdx;
					oi.glowTexIdx  = 0xFFFFFFFFu;
					for (int e = 0; e < 5; e++) oi.extraTexIdx[e] = 0xFFFFFFFFu;
					oi.xespFlags   = (pl.xespFlags & 0x1Fu);
				}
				insts.push_back(oi);
			}
		}
	}
	}

	if (mode == 0) {
		++ctx.outerStaticCellLoads;
		if (ctx.outerStaticCellLoads == 24u || (ctx.outerStaticCellLoads % 64u) == 0u) {
			Log("outerStaticPool loads=%u verts=%u/%u idx=%u/%u rmaos=%u",
				ctx.outerStaticCellLoads,
				ctx.outerVertCursor, AssetServerCtx::kStaticMaxVerts,
				ctx.outerIdxCursor, AssetServerCtx::kStaticMaxIndices,
				ctx.outerRmaosHits);
		}
	}

	// Emit real ESM splat-textured outer-ring terrain quadrants (4 x 17x17 quads = 33x33 cell grid)
	if (mode == 1) {
		NvrEsm::CellLandData land = {};
		if (ctx.outerCatalog.ReadCellLand(cx, cy, land)) {
			const uint32_t slot = req.flags;
			batchVertStart = AssetServerCtx::kTerrainVertBase + slot * AssetServerCtx::kTerrainSlotVerts;
			batchIdxStart  = AssetServerCtx::kTerrainIdxBase  + slot * AssetServerCtx::kTerrainSlotIdx;
			uint32_t localVertCursor = batchVertStart;
			uint32_t localIdxCursor  = batchIdxStart;

			const float cellOrgX = (float)cx * 4096.0f;
			const float cellOrgY = (float)cy * 4096.0f;
			for (int q = 0; q < 4; q++) {
				if ((localVertCursor - batchVertStart) + 289u > AssetServerCtx::kTerrainSlotVerts ||
				    (localIdxCursor  - batchIdxStart)  + 1536u > AssetServerCtx::kTerrainSlotIdx) break;
				const int r0 = (q & 2) ? 16 : 0;
				const int c0 = (q & 1) ? 16 : 0;
				const NvrEsm::LandQuadData& qd = land.quads[q];

				const int32_t vOff = (int32_t)localVertCursor;
				const uint32_t iFirst = localIdxCursor;
				float bmin[3] = { 1e30f, 1e30f, 1e30f };
				float bmax[3] = { -1e30f, -1e30f, -1e30f };

				for (int lr = 0; lr < 17; lr++) {
					const int r = r0 + lr;
					for (int lc = 0; lc < 17; lc++) {
						const int c = c0 + lc;
						const int pIdx = lr * 17 + lc;
						const float lx = (float)c * 128.0f;
						const float ly = (float)r * 128.0f;
						const float lz = land.heights[r][c];
						bmin[0] = (std::min)(bmin[0], lx); bmin[1] = (std::min)(bmin[1], ly); bmin[2] = (std::min)(bmin[2], lz);
						bmax[0] = (std::max)(bmax[0], lx); bmax[1] = (std::max)(bmax[1], ly); bmax[2] = (std::max)(bmax[2], lz);

						const float nx = land.normals[r][c][0];
						const float ny = land.normals[r][c][1];
						const float nz = land.normals[r][c][2];
						// Tangent along +X projected orthogonal to vertex normal
						float tx = 1.0f - nx * nx, ty = -nx * ny, tz = -nx * nz;
						const float tlen = sqrtf(tx * tx + ty * ty + tz * tz);
						if (tlen > 1.0e-5f) { tx /= tlen; ty /= tlen; tz /= tlen; }
						else { tx = 1.0f; ty = 0.0f; tz = 0.0f; }

						NvrGpuWorldVertex v = {};
						v.posU[0]    = lx;
						v.posU[1]    = ly;
						v.posU[2]    = lz;
						v.posU[3]    = (float)c * 0.5f;
						v.normV[0]   = nx;
						v.normV[1]   = ny;
						v.normV[2]   = nz;
						v.normV[3]   = (float)r * 0.5f;
						v.tanSign[0] = tx;
						v.tanSign[1] = ty;
						v.tanSign[2] = tz;
						v.tanSign[3] = 1.0f;
						const uint32_t vr = land.vclr[r][c][0];
						const uint32_t vg = land.vclr[r][c][1];
						const uint32_t vb = land.vclr[r][c][2];
						v.extra[0]   = (255u << 24) | (vr << 16) | (vg << 8) | vb;
						v.extra[1]   = (uint32_t)qd.weights[pIdx][0]
						             | ((uint32_t)qd.weights[pIdx][1] << 8)
						             | ((uint32_t)qd.weights[pIdx][2] << 16)
						             | ((uint32_t)qd.weights[pIdx][3] << 24);
						newVerts.push_back(v);
					}
				}

				for (int lr = 0; lr < 16; lr++) {
					for (int lc = 0; lc < 16; lc++) {
						const uint32_t v00 = (uint32_t)(lr * 17 + lc);
						const uint32_t v10 = v00 + 1u;
						const uint32_t v01 = v00 + 17u;
						const uint32_t v11 = v01 + 1u;
						newIndices.push_back(v00); newIndices.push_back(v10); newIndices.push_back(v11);
						newIndices.push_back(v00); newIndices.push_back(v11); newIndices.push_back(v01);
					}
				}
				localVertCursor += 289u;
				localIdxCursor  += 1536u;

				NvrOuterSubmeshInst ti = {};
				ti.firstIndex    = iFirst;
				ti.indexCount    = 1536u;
				ti.vertexOffset  = vOff;
				ti.flags         = (4u << 8u) | 0x0008u | 0x2000u | 0x1000u | 0x0040u; // matClass=4 (LAND), HAS_SUN | IS_EXTERIOR | HAS_VCOLOR | HAS_TANGENT
				ti.pos[0]        = cellOrgX;
				ti.pos[1]        = cellOrgY;
				ti.pos[2]        = 0.0f;
				ti.scale         = 1.0f;
				memcpy(ti.bmin, bmin, 12);
				memcpy(ti.bmax, bmax, 12);
				ti.specPower     = 10.0f;
				ti.diffTexIdx    = internTex(qd.layers[0].diff);
				ti.normTexIdx    = internTex(qd.layers[0].norm);
				ti.glowTexIdx    = internTex(qd.layers[1].diff);
				ti.extraTexIdx[0]= internTex(qd.layers[2].diff);
				ti.extraTexIdx[1]= internTex(qd.layers[3].diff);
				ti.extraTexIdx[2]= internTex(qd.layers[1].norm);
				ti.extraTexIdx[3]= internTex(qd.layers[2].norm);
				ti.extraTexIdx[4]= internTex(qd.layers[3].norm);
				insts.push_back(ti);
			}

			// Emit cell water sheet (Lake Mead, Lake Las Vegas, Colorado River, basins) where terrain dips below waterZ
			float waterZ = 0.0f, shallowRgb[3] = {}, deepRgb[3] = {};
			bool isDefWater = false;
			if (ctx.outerCatalog.GetCellWater(cx, cy, waterZ, shallowRgb, deepRgb, isDefWater)) {
				bool anyWetVert = false;
				for (int r = 0; r < 33 && !anyWetVert; r++) {
					for (int c = 0; c < 33; c++) {
						if (land.heights[r][c] < waterZ + 4.0f) { anyWetVert = true; break; }
					}
				}
				if (anyWetVert &&
				    (localVertCursor - batchVertStart) + 81u <= AssetServerCtx::kTerrainSlotVerts &&
				    (localIdxCursor  - batchIdxStart)  + 384u <= AssetServerCtx::kTerrainSlotIdx) {
					const int32_t wVertOff = (int32_t)localVertCursor;
					const uint32_t wIdxFirst = localIdxCursor;
					const uint32_t sr = (uint32_t)std::clamp((int)(shallowRgb[0] * 255.0f + 0.5f), 0, 255);
					const uint32_t sg = (uint32_t)std::clamp((int)(shallowRgb[1] * 255.0f + 0.5f), 0, 255);
					const uint32_t sb = (uint32_t)std::clamp((int)(shallowRgb[2] * 255.0f + 0.5f), 0, 255);

					for (int lr = 0; lr < 9; lr++) {
						for (int lc = 0; lc < 9; lc++) {
							const float lx = (float)lc * 512.0f;
							const float ly = (float)lr * 512.0f;
							const float landH = land.heights[lr * 4][lc * 4];
							const float depthNorm = std::clamp((waterZ - landH) / 450.0f, 0.0f, 1.0f);
							const uint32_t da = (uint32_t)std::clamp((int)(depthNorm * 254.0f + 0.5f), 0, 254);

							NvrGpuWorldVertex v = {};
							v.posU[0]    = lx;
							v.posU[1]    = ly;
							v.posU[2]    = waterZ;
							v.posU[3]    = (float)lc * 0.125f;
							v.normV[0]   = 0.0f;
							v.normV[1]   = 0.0f;
							v.normV[2]   = 1.0f;
							v.normV[3]   = (float)lr * 0.125f;
							v.tanSign[0] = 1.0f;
							v.tanSign[1] = 0.0f;
							v.tanSign[2] = 0.0f;
							v.tanSign[3] = 1.0f;
							v.extra[0]   = (da << 24) | (sr << 16) | (sg << 8) | sb;
							newVerts.push_back(v);
						}
					}

					uint32_t wIdxCount = 0;
					float wMinX = 4096.0f, wMinY = 4096.0f, wMaxX = 0.0f, wMaxY = 0.0f;
					for (int lr = 0; lr < 8; lr++) {
						for (int lc = 0; lc < 8; lc++) {
							bool wetQuad = false;
							for (int dr = 0; dr <= 4 && !wetQuad; dr++) {
								for (int dc = 0; dc <= 4; dc++) {
									if (land.heights[lr * 4 + dr][lc * 4 + dc] < waterZ + 8.0f) { wetQuad = true; break; }
								}
							}
							if (!wetQuad) continue;
							const uint32_t v00 = (uint32_t)(lr * 9 + lc);
							const uint32_t v10 = v00 + 1u;
							const uint32_t v01 = v00 + 9u;
							const uint32_t v11 = v01 + 1u;
							newIndices.push_back(v00); newIndices.push_back(v10); newIndices.push_back(v11);
							newIndices.push_back(v00); newIndices.push_back(v11); newIndices.push_back(v01);
							wIdxCount += 6u;
							wMinX = (std::min)(wMinX, (float)lc * 512.0f);
							wMinY = (std::min)(wMinY, (float)lr * 512.0f);
							wMaxX = (std::max)(wMaxX, (float)(lc + 1) * 512.0f);
							wMaxY = (std::max)(wMaxY, (float)(lr + 1) * 512.0f);
						}
					}
					if (wIdxCount > 0u) {
						localVertCursor += 81u;
						localIdxCursor  += wIdxCount;
						NvrOuterSubmeshInst wi = {};
						wi.firstIndex   = wIdxFirst;
						wi.indexCount   = wIdxCount;
						wi.vertexOffset = wVertOff;
						wi.flags        = (1u << 8u) | 0x00080000u | 0x0008u | 0x0004u | 0x2000u | 0x1000u; // matClass=1 | GW_FLAG_OUTER_WATER | HAS_SUN | SPECULAR | IS_EXTERIOR | HAS_VCOLOR
						wi.pos[0]       = cellOrgX;
						wi.pos[1]       = cellOrgY;
						wi.pos[2]       = 0.0f;
						wi.scale        = 1.0f;
						wi.bmin[0]      = wMinX; wi.bmin[1] = wMinY; wi.bmin[2] = waterZ - 4.0f;
						wi.bmax[0]      = wMaxX; wi.bmax[1] = wMaxY; wi.bmax[2] = waterZ + 4.0f;
						wi.emit[0]      = deepRgb[0];
						wi.emit[1]      = deepRgb[1];
						wi.emit[2]      = deepRgb[2];
						wi.specPower    = 10.0f;
						wi.diffTexIdx   = internTex("textures\\water\\water_nrm.dds");
						wi.normTexIdx   = wi.diffTexIdx;
						wi.glowTexIdx   = 0xFFFFFFFFu;
						for (int e = 0; e < 5; e++) wi.extraTexIdx[e] = 0xFFFFFFFFu;
						insts.push_back(wi);
					} else {
						newVerts.resize(newVerts.size() - 81u);
					}
				}
			}
		}
	}

	// Emit GPU-batched distant grass chunks scattered onto this cell's LAND heightfield (1 draw per grass texture)
	if (mode == 2) {
		NvrEsm::CellLandData land = {};
		if (ctx.outerCatalog.ReadCellLand(cx, cy, land)) {
			const float cellOrgX = (float)cx * 4096.0f;
			const float cellOrgY = (float)cy * 4096.0f;

			struct GrassBatch {
				std::string diffTex;
				std::string normTex;
				std::vector<NvrGpuWorldVertex> verts;
				std::vector<uint32_t> indices;
				float bmin[3] = { 1e30f, 1e30f, 1e30f };
				float bmax[3] = { -1e30f, -1e30f, -1e30f };
			};
			std::unordered_map<std::string, GrassBatch> batches;
			std::vector<uint8_t> nifBytes;

			auto hashU32 = [](uint32_t x) -> uint32_t {
				x ^= x >> 16; x *= 0x7feb352du;
				x ^= x >> 15; x *= 0x846ca68bu;
				x ^= x >> 16;
				return x;
			};

			float cellWaterZ = 0.0f, wShallowTmp[3] = {}, wDeepTmp[3] = {};
			bool wDefTmp = false;
			const bool hasCellWater = ctx.outerCatalog.GetCellWater(cx, cy, cellWaterZ, wShallowTmp, wDeepTmp, wDefTmp);

			constexpr int kGrid = 28; // 28x28 = 784 candidate tufts per cell
			constexpr int kGridTot = kGrid * kGrid;
			constexpr float kStep = 4096.0f / (float)kGrid;
			const uint32_t cellSeed = hashU32((uint32_t)(cx * 73856093) ^ (uint32_t)(cy * 19349663));
			uint32_t tuftsEmitted = 0;
			uint32_t slotVertsUsed = 0;
			uint32_t slotIdxUsed = 0;
			for (int iter = 0; iter < kGridTot && tuftsEmitted < 400u; iter++) {
				const int cellIdx = (int)(((uint32_t)iter * 317u + cellSeed) % (uint32_t)kGridTot);
				const int gy = cellIdx / kGrid;
				const int gx = cellIdx % kGrid;
				const uint32_t seed = hashU32(cellSeed ^ (uint32_t)(gy * 83492791 + gx * 2971215073u));
				const float jx = ((float)(seed & 0xFFu) / 255.0f - 0.5f) * (kStep * 0.80f);
				const float jy = ((float)((seed >> 8) & 0xFFu) / 255.0f - 0.5f) * (kStep * 0.80f);
				const float lx = std::clamp(((float)gx + 0.5f) * kStep + jx, 16.0f, 4080.0f);
				const float ly = std::clamp(((float)gy + 0.5f) * kStep + jy, 16.0f, 4080.0f);

				const float fc = lx / 128.0f;
				const float fr = ly / 128.0f;
				const int c0 = std::clamp((int)floorf(fc), 0, 31);
				const int r0 = std::clamp((int)floorf(fr), 0, 31);
				const float tx = fc - (float)c0;
				const float ty = fr - (float)r0;

				const float h00 = land.heights[r0][c0],     h10 = land.heights[r0][c0 + 1];
				const float h01 = land.heights[r0 + 1][c0], h11 = land.heights[r0 + 1][c0 + 1];
				const float lz = (h00 * (1.0f - tx) + h10 * tx) * (1.0f - ty) + (h01 * (1.0f - tx) + h11 * tx) * ty;
				if (hasCellWater && lz < cellWaterZ + 6.0f) continue;

				const float nz = land.normals[r0][c0][2];
				const int q = ((r0 >= 16) ? 2 : 0) | ((c0 >= 16) ? 1 : 0);
				const int lr = (r0 >= 16) ? (r0 - 16) : r0;
				const int lc = (c0 >= 16) ? (c0 - 16) : c0;
				const int pIdx = lr * 17 + lc;
				const NvrEsm::LandQuadData& qd = land.quads[q];

				uint32_t candFids[4] = {};
				uint32_t candWeights[4] = {};
				uint32_t candCount = 0;
				uint32_t totalGrassWeight = 0;
				for (int k = 0; k < 4; k++) {
					const uint8_t w = qd.weights[pIdx][k];
					if (w < 48u || !qd.layerFids[k]) continue;
					auto gitCheck = ctx.outerCatalog.ltexGrasses.find(qd.layerFids[k]);
					if (gitCheck == ctx.outerCatalog.ltexGrasses.end() || gitCheck->second.empty()) continue;
					candFids[candCount] = qd.layerFids[k];
					candWeights[candCount] = w;
					totalGrassWeight += w;
					candCount++;
				}
				if (candCount == 0u || totalGrassWeight < 48u) continue;

				const uint32_t hPick = hashU32(seed ^ 0x517cc1b7u);
				uint32_t rPick = hPick % totalGrassWeight;
				uint32_t ltexFid = candFids[0];
				for (uint32_t ci = 0; ci < candCount; ci++) {
					if (rPick < candWeights[ci]) { ltexFid = candFids[ci]; break; }
					rPick -= candWeights[ci];
				}
				auto git = ctx.outerCatalog.ltexGrasses.find(ltexFid);
				if (git == ctx.outerCatalog.ltexGrasses.end() || git->second.empty()) continue;

				const uint32_t h2 = hashU32(seed ^ 0x9E3779B9u);
				const uint32_t grasFid = git->second[h2 % git->second.size()];
				auto dfit = ctx.outerCatalog.grasDefs.find(grasFid);
				if (dfit == ctx.outerCatalog.grasDefs.end()) continue;
				const NvrEsm::GrasDef& gd = dfit->second;

				const float minCos = cosf(std::clamp((float)gd.maxSlope, 5.0f, 89.0f) * 0.0174532925f);
				if (nz < minCos) continue;
				const uint32_t prob = (uint32_t)std::clamp((int)gd.density * 6 + 64, 96, 255);
				if (((h2 >> 8) & 0xFFu) >= prob) continue;

				AssetServerCtx::OuterGrassMeshEntry& ge = ctx.outerGrassCache[gd.nifPath];
				if (!ge.tried) {
					ge.tried = true;
					if (ctx.fs.ReadAsset(gd.nifPath.c_str(), true, true, nifBytes)) {
						NvrNif::ExtractStatic(nifBytes, ge.subs);
						for (NvrNif::ParsedSubmesh& ps : ge.subs) {
							if (ps.vertices.size() <= 16u || ps.indices.empty()) continue;
							float uMin = 1e9f, uMax = -1e9f, vMin = 1e9f, vMax = -1e9f;
							float zMid = 0.5f * (ps.bmin[2] + ps.bmax[2]);
							float vTopSum = 0.0f, vBotSum = 0.0f;
							int nTop = 0, nBot = 0;
							for (const NvrGpuWorldVertex& gv : ps.vertices) {
								uMin = (std::min)(uMin, gv.posU[3]);
								uMax = (std::max)(uMax, gv.posU[3]);
								vMin = (std::min)(vMin, gv.normV[3]);
								vMax = (std::max)(vMax, gv.normV[3]);
								if (gv.posU[2] >= zMid) { vTopSum += gv.normV[3]; nTop++; }
								else                    { vBotSum += gv.normV[3]; nBot++; }
							}
							uMin = std::clamp(uMin, 0.0f, 1.0f);
							uMax = std::clamp(uMax, 0.0f, 1.0f);
							vMin = std::clamp(vMin, 0.0f, 1.0f);
							vMax = std::clamp(vMax, 0.0f, 1.0f);
							if (uMax <= uMin + 1.0e-3f) { uMin = 0.0f; uMax = 1.0f; }
							if (vMax <= vMin + 1.0e-3f) { vMin = 0.0f; vMax = 1.0f; }
							const float vTopMean = (nTop > 0) ? (vTopSum / (float)nTop) : vMin;
							const float vBotMean = (nBot > 0) ? (vBotSum / (float)nBot) : vMax;
							const float vTop = (vTopMean <= vBotMean) ? vMin : vMax;
							const float vBot = (vTopMean <= vBotMean) ? vMax : vMin;

							const float halfW = (std::max)(18.0f, (std::max)(ps.bmax[0] - ps.bmin[0], ps.bmax[1] - ps.bmin[1]) * 0.5f);
							const float zMin = ps.bmin[2];
							const float zMax = (std::max)(ps.bmax[2], zMin + 24.0f);
							static const float kPlaneAngs[3] = { 0.0f, 1.04719755f, 2.09439510f };

							std::vector<NvrGpuWorldVertex> cVerts;
							std::vector<uint32_t> cIdx;
							cVerts.reserve(12u);
							cIdx.reserve(18u);
							auto addV = [](float px, float py, float pz, float u, float vC, float nx, float ny) {
								NvrGpuWorldVertex v = {};
								v.posU[0] = px; v.posU[1] = py; v.posU[2] = pz; v.posU[3] = u;
								float vx = nx * 0.25f, vy = ny * 0.25f, vz = 0.97f;
								const float len = sqrtf(vx * vx + vy * vy + vz * vz);
								if (len > 1.0e-5f) { vx /= len; vy /= len; vz /= len; }
								v.normV[0] = vx; v.normV[1] = vy; v.normV[2] = vz; v.normV[3] = vC;
								v.tanSign[0] = 1.0f; v.tanSign[1] = 0.0f; v.tanSign[2] = 0.0f; v.tanSign[3] = 0.0f;
								v.extra[0] = 0xFFFFFFFFu;
								return v;
							};
							for (int p = 0; p < 3; p++) {
								const float ca = cosf(kPlaneAngs[p]), sa = sinf(kPlaneAngs[p]);
								const float x0 = -ca * halfW, y0 = -sa * halfW;
								const float x1 =  ca * halfW, y1 =  sa * halfW;
								const float tx0 = x0 * 1.15f, ty0 = y0 * 1.15f;
								const float tx1 = x1 * 1.15f, ty1 = y1 * 1.15f;
								const uint32_t vb = (uint32_t)cVerts.size();
								cVerts.push_back(addV(x0,  y0,  zMin, uMin, vBot, -ca, -sa));
								cVerts.push_back(addV(x1,  y1,  zMin, uMax, vBot,  ca,  sa));
								cVerts.push_back(addV(tx1, ty1, zMax, uMax, vTop,  ca,  sa));
								cVerts.push_back(addV(tx0, ty0, zMax, uMin, vTop, -ca, -sa));
								cIdx.push_back(vb + 0u); cIdx.push_back(vb + 1u); cIdx.push_back(vb + 2u);
								cIdx.push_back(vb + 0u); cIdx.push_back(vb + 2u); cIdx.push_back(vb + 3u);
							}
							ps.vertices = std::move(cVerts);
							ps.indices  = std::move(cIdx);
						}
					}
				}
				if (ge.subs.empty()) continue;

				uint32_t tuftV = 0u, tuftI = 0u;
				for (const NvrNif::ParsedSubmesh& ps : ge.subs) {
					if (ps.vertices.empty() || ps.indices.empty() || ps.diffuseTex.empty()) continue;
					tuftV += (uint32_t)ps.vertices.size();
					tuftI += (uint32_t)ps.indices.size();
				}
				if (!tuftV || !tuftI) continue;
				if (slotVertsUsed + tuftV > AssetServerCtx::kGrassSlotVerts ||
				    slotIdxUsed   + tuftI > AssetServerCtx::kGrassSlotIdx)
					break;

				const float yaw = ((float)((h2 >> 16) & 0xFFu) / 255.0f) * 6.2831853f;
				const float cyw = cosf(yaw), syw = sinf(yaw);
				const float rVar = 1.0f + (((float)((h2 >> 24) & 0xFFu) / 255.0f) * 2.0f - 1.0f) * (gd.heightRange * 0.5f);
				const float scXY = 1.45f * rVar;
				const float scZ  = 1.30f * rVar;
				const uint32_t vr = land.vclr[r0][c0][0];
				const uint32_t vg = land.vclr[r0][c0][1];
				const uint32_t vb = land.vclr[r0][c0][2];

				for (const NvrNif::ParsedSubmesh& ps : ge.subs) {
					if (ps.vertices.empty() || ps.indices.empty() || ps.diffuseTex.empty()) continue;
					GrassBatch& b = batches[ps.diffuseTex];
					if (b.diffTex.empty()) { b.diffTex = ps.diffuseTex; b.normTex = ps.normalTex; }
					const uint32_t baseV = (uint32_t)b.verts.size();
					for (NvrGpuWorldVertex v : ps.vertices) {
						const float vx = v.posU[0] * scXY, vy = v.posU[1] * scXY, vz = v.posU[2] * scZ;
						const float rx = vx * cyw - vy * syw + lx;
						const float ry = vx * syw + vy * cyw + ly;
						const float rz = vz + lz - 2.0f;
						v.posU[0] = rx; v.posU[1] = ry; v.posU[2] = rz;
						const float nx = v.normV[0], ny = v.normV[1];
						v.normV[0] = nx * cyw - ny * syw;
						v.normV[1] = nx * syw + ny * cyw;
						v.extra[0] = (255u << 24) | (vr << 16) | (vg << 8) | vb;
						b.bmin[0] = (std::min)(b.bmin[0], rx); b.bmin[1] = (std::min)(b.bmin[1], ry); b.bmin[2] = (std::min)(b.bmin[2], rz);
						b.bmax[0] = (std::max)(b.bmax[0], rx); b.bmax[1] = (std::max)(b.bmax[1], ry); b.bmax[2] = (std::max)(b.bmax[2], rz);
						b.verts.push_back(v);
					}
					for (uint32_t idx : ps.indices) b.indices.push_back(baseV + idx);
				}
				slotVertsUsed += tuftV;
				slotIdxUsed   += tuftI;
				tuftsEmitted++;
			}

			const uint32_t slot = req.flags;
			batchVertStart = AssetServerCtx::kGrassVertBase + slot * AssetServerCtx::kGrassSlotVerts;
			batchIdxStart  = AssetServerCtx::kGrassIdxBase  + slot * AssetServerCtx::kGrassSlotIdx;
			uint32_t localVertCursor = batchVertStart;
			uint32_t localIdxCursor  = batchIdxStart;

			for (auto& kv : batches) {
				GrassBatch& b = kv.second;
				const uint32_t nv = (uint32_t)b.verts.size();
				const uint32_t ni = (uint32_t)b.indices.size();
				if (!nv || !ni) continue;
				if ((localVertCursor - batchVertStart) + nv > AssetServerCtx::kGrassSlotVerts ||
				    (localIdxCursor  - batchIdxStart)  + ni > AssetServerCtx::kGrassSlotIdx) break;

				NvrOuterSubmeshInst gi = {};
				gi.firstIndex   = localIdxCursor;
				gi.indexCount   = ni;
				gi.vertexOffset = (int32_t)localVertCursor;
				gi.flags        = (2u << 8u) | 0x0001u | 0x0002u | 0x0008u | 0x2000u | 0x1000u | 0x00020000u; // matClass=2, TWO_SIDED | ALPHA_TEST | HAS_SUN | IS_EXTERIOR | HAS_VCOLOR | GW_FLAG_OUTER_GRASS
				gi.pos[0]       = cellOrgX;
				gi.pos[1]       = cellOrgY;
				gi.pos[2]       = 0.0f;
				gi.scale        = 1.0f;
				gi.alphaRef     = 0.35f;
				memcpy(gi.bmin, b.bmin, 12);
				memcpy(gi.bmax, b.bmax, 12);
				gi.specPower    = 10.0f;
				gi.diffTexIdx   = internTex(b.diffTex);
				gi.normTexIdx   = internTex(b.normTex);
				gi.glowTexIdx   = 0xFFFFFFFFu;
				for (int e = 0; e < 5; e++) gi.extraTexIdx[e] = 0xFFFFFFFFu;

				newVerts.insert(newVerts.end(), b.verts.begin(), b.verts.end());
				newIndices.insert(newIndices.end(), b.indices.begin(), b.indices.end());
				localVertCursor += nv;
				localIdxCursor  += ni;
				insts.push_back(gi);
			}
		}
	}

	uint64_t signalVal = 0;
	if (!newVerts.empty() || !newIndices.empty()) {
		const size_t vBytes = newVerts.size() * sizeof(NvrGpuWorldVertex);
		const size_t iBytes = newIndices.size() * sizeof(uint32_t);
		if (!EnsureStaging(ctx, vBytes + iBytes)) {
			c.status = -3;
			strncpy_s(c.detail, sizeof(c.detail), "outer staging alloc failed", _TRUNCATE);
			PushCompletion(ctx, c);
			return;
		}
		if (vBytes) memcpy(ctx.staging.mapped, newVerts.data(), vBytes);
		if (iBytes) memcpy((uint8_t*)ctx.staging.mapped + vBytes, newIndices.data(), iBytes);

		vkResetFences(ctx.vk.device, 1, &ctx.cmdFence);
		vkResetCommandBuffer(ctx.cmdBuf, 0);
		VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(ctx.cmdBuf, &bi);

		VkBufferMemoryBarrier bars[2] = {};
		uint32_t barCount = 0;
		if (vBytes) {
			VkBufferCopy vc = { 0, (VkDeviceSize)batchVertStart * sizeof(NvrGpuWorldVertex), vBytes };
			vkCmdCopyBuffer(ctx.cmdBuf, ctx.staging.buffer, ctx.outerVertBuf.buffer, 1, &vc);
			bars[barCount].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
			bars[barCount].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			bars[barCount].buffer = ctx.outerVertBuf.buffer;
			bars[barCount].offset = vc.dstOffset;
			bars[barCount].size   = vBytes;
			barCount++;
		}
		if (iBytes) {
			VkBufferCopy ic = { vBytes, (VkDeviceSize)batchIdxStart * sizeof(uint32_t), iBytes };
			vkCmdCopyBuffer(ctx.cmdBuf, ctx.staging.buffer, ctx.outerIdxBuf.buffer, 1, &ic);
			bars[barCount].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
			bars[barCount].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			bars[barCount].buffer = ctx.outerIdxBuf.buffer;
			bars[barCount].offset = ic.dstOffset;
			bars[barCount].size   = iBytes;
			barCount++;
		}
		vkCmdPipelineBarrier(ctx.cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
			0, 0, nullptr, barCount, bars, 0, nullptr);
		vkEndCommandBuffer(ctx.cmdBuf);

		signalVal = ++ctx.nextTimeline;
		VkTimelineSemaphoreSubmitInfo tsInfo = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
		tsInfo.signalSemaphoreValueCount = 1;
		tsInfo.pSignalSemaphoreValues    = &signalVal;

		VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tsInfo };
		si.commandBufferCount   = 1;
		si.pCommandBuffers      = &ctx.cmdBuf;
		si.signalSemaphoreCount = 1;
		si.pSignalSemaphores    = &ctx.semDone;

		VkResult vr = vkQueueSubmit(ctx.queue, 1, &si, ctx.cmdFence);
		if (vr != VK_SUCCESS) {
			c.status = -4;
			snprintf(c.detail, sizeof(c.detail), "vkQueueSubmit %d", (int)vr);
			PushCompletion(ctx, c);
			return;
		}
		vkWaitForFences(ctx.vk.device, 1, &ctx.cmdFence, VK_TRUE, UINT64_MAX);
	}

	const size_t totalCap = ctx.bulkPtr ? (size_t)ctx.shared->bulkBytes : 0u;
	const size_t bulkOff  = (req.resourceId < totalCap) ? (size_t)req.resourceId : 0u;
	const size_t cap      = (req.size > 0 && bulkOff + (size_t)req.size <= totalCap) ? (size_t)req.size : (totalCap - bulkOff);
	uint8_t* dstBulk      = ctx.bulkPtr ? (ctx.bulkPtr + bulkOff) : nullptr;
	size_t texBytes = 0;
	for (const std::string& tp : texPaths) texBytes += tp.size() + 1u;
	const size_t headerBytes = sizeof(NvrOuterCellHeader);
	const size_t availForInsts = (cap > headerBytes + texBytes) ? (cap - headerBytes - texBytes) : 0u;
	const uint32_t instCount = (uint32_t)std::min<size_t>(insts.size(), availForInsts / sizeof(NvrOuterSubmeshInst));
	const uint32_t texOff = (uint32_t)(headerBytes + (size_t)instCount * sizeof(NvrOuterSubmeshInst));
	const uint32_t totalBytes = (uint32_t)(texOff + texBytes);

	if (totalBytes <= cap && dstBulk) {
		NvrOuterCellHeader hdr = {};
		hdr.cellX          = cx;
		hdr.cellY          = cy;
		hdr.instCount      = instCount;
		hdr.texCount       = (uint32_t)texPaths.size();
		hdr.texTableOffset = texOff;
		hdr.totalBytes     = totalBytes;
		memcpy(dstBulk, &hdr, sizeof(hdr));
		if (instCount > 0)
			memcpy(dstBulk + headerBytes, insts.data(), (size_t)instCount * sizeof(NvrOuterSubmeshInst));
		size_t wp = texOff;
		for (const std::string& tp : texPaths) {
			memcpy(dstBulk + wp, tp.data(), tp.size());
			dstBulk[wp + tp.size()] = '\0';
			wp += tp.size() + 1u;
		}
	} else {
		c.status = -5;
		strncpy_s(c.detail, sizeof(c.detail), "cell bulk overflow", _TRUNCATE);
		PushCompletion(ctx, c);
		return;
	}

	c.status      = 0;
	c.timelineVal = signalVal;
	c.bufferSize  = totalBytes;
	snprintf(c.detail, sizeof(c.detail), "cell=(%d,%d) inst=%u tex=%u v=%u i=%u",
		cx, cy, instCount, (unsigned)texPaths.size(), ctx.outerVertCursor, ctx.outerIdxCursor);
	PushCompletion(ctx, c);
}

inline int RunAssetServer(int argc, wchar_t** argv, const wchar_t* logName) {
	const wchar_t* shmName = nullptr;
	for (int i = 1; i + 1 < argc; i++) {
		if (!wcscmp(argv[i], L"--shm")) shmName = argv[i + 1];
	}
	OpenLog(logName ? logName : L"NvrAssetHelper.log");
	if (!shmName) {
		Log("asset-server: missing --shm <name>");
		return 1;
	}

	AssetServerCtx ctx = {};
	for (int attempt = 0; attempt < 200; attempt++) {
		ctx.shmHandle = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, shmName);
		if (ctx.shmHandle) break;
		Sleep(5);
	}
	if (!ctx.shmHandle) {
		Log("asset-server: OpenFileMappingW failed (%lu)", GetLastError());
		return 2;
	}
	ctx.shared = (NvrAssetShared*)MapViewOfFile(ctx.shmHandle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NvrAssetShared));
	if (!ctx.shared || ctx.shared->magic != NVR_ASSET_PROTOCOL_MAGIC || ctx.shared->version != NVR_ASSET_PROTOCOL_VERSION) {
		Log("asset-server: invalid shared header");
		return 2;
	}

	auto failAsset = [&](const char* msg) -> int {
		Log("asset-server FAILED: %s", msg);
		strncpy_s(ctx.shared->statusMsg, sizeof(ctx.shared->statusMsg), msg, _TRUNCATE);
		MemoryBarrier();
		ctx.shared->state = NVR_ASSET_STATE_FAILED;
		if (ctx.doneEvent) SetEvent(ctx.doneEvent);
		return 3;
	};

	const std::wstring base(shmName);
	ctx.reqEvent  = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, (base + NVR_ASSET_SHM_REQ_SUFFIX).c_str());
	ctx.doneEvent = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, (base + NVR_ASSET_SHM_DONE_SUFFIX).c_str());
	ctx.bulkHandle = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, (base + NVR_ASSET_SHM_BULK_SUFFIX).c_str());
	if (!ctx.reqEvent || !ctx.doneEvent || !ctx.bulkHandle)
		return failAsset("missing IPC events or bulk SHM");

	ctx.bulkPtr = (uint8_t*)MapViewOfFile(ctx.bulkHandle, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)ctx.shared->bulkBytes);
	if (!ctx.bulkPtr)
		return failAsset("MapViewOfFile bulk SHM failed");

	ctx.parentProc = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, ctx.shared->parentPid);
	if (!ctx.parentProc)
		return failAsset("OpenProcess(parentPid) failed");

	while (!ctx.shared->setupDone && !ctx.shared->quit) {
		if (WaitForSingleObject(ctx.parentProc, 5) == WAIT_OBJECT_0) return 0;
	}
	if (ctx.shared->quit) return 0;

	if (!CreateVulkanDevice(ctx.vk, ctx.shared->deviceLuid, ctx.shared->deviceLuidValid != 0, ctx.shared->deviceUuid, false))
		return failAsset(ctx.shared->statusMsg[0] ? ctx.shared->statusMsg : "CreateVulkanDevice(non-RT) failed");

	ctx.queue = ctx.vk.queue;
	ctx.getMemoryWin32Handle = (PFN_vkGetMemoryWin32HandleKHR)vkGetDeviceProcAddr(ctx.vk.device, "vkGetMemoryWin32HandleKHR");
	ctx.getSemaphoreCounter  = (PFN_vkGetSemaphoreCounterValue)vkGetDeviceProcAddr(ctx.vk.device, "vkGetSemaphoreCounterValue");
	if (!ctx.getMemoryWin32Handle || !ctx.vk.importSemaphoreWin32Handle)
		return failAsset("missing VK_KHR_external_memory_win32 / semaphore entry points");

	VkSemaphoreTypeCreateInfo semType = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
	semType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	semType.initialValue  = 0;
	VkSemaphoreCreateInfo semInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &semType };
	if (vkCreateSemaphore(ctx.vk.device, &semInfo, nullptr, &ctx.semDone) != VK_SUCCESS)
		return failAsset("vkCreateSemaphore(timeline) failed");

	VkImportSemaphoreWin32HandleInfoKHR impSem = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR };
	impSem.semaphore  = ctx.semDone;
	impSem.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
	impSem.handle     = (HANDLE)(uintptr_t)ctx.shared->semDoneHandle;
	const VkResult semVr = ctx.vk.importSemaphoreWin32Handle(ctx.vk.device, &impSem);
	CloseHandle((HANDLE)(uintptr_t)ctx.shared->semDoneHandle);
	if (semVr != VK_SUCCESS)
		return failAsset("vkImportSemaphoreWin32HandleKHR failed");

	VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	poolInfo.queueFamilyIndex = ctx.vk.queueFamily;
	if (vkCreateCommandPool(ctx.vk.device, &poolInfo, nullptr, &ctx.cmdPool) != VK_SUCCESS)
		return failAsset("vkCreateCommandPool failed");

	VkCommandBufferAllocateInfo cbInfo = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	cbInfo.commandPool        = ctx.cmdPool;
	cbInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbInfo.commandBufferCount = 1;
	if (vkAllocateCommandBuffers(ctx.vk.device, &cbInfo, &ctx.cmdBuf) != VK_SUCCESS)
		return failAsset("vkAllocateCommandBuffers failed");

	VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	if (vkCreateFence(ctx.vk.device, &fenceInfo, nullptr, &ctx.cmdFence) != VK_SUCCESS)
		return failAsset("vkCreateFence failed");

	ctx.fs.dataDir = ctx.shared->dataDir;
	uint32_t loadedBsas = 0;
	const uint32_t bsaN = std::min<uint32_t>(ctx.shared->bsaCount, NVR_ASSET_MAX_BSAS);
	for (uint32_t i = 0; i < bsaN; i++) {
		if (ctx.shared->bsaNames[i][0] && ctx.fs.LoadBsa(ctx.shared->bsaNames[i])) loadedBsas++;
	}

	VkDeviceSize devLocalBytes = 0;
	for (uint32_t h = 0; h < ctx.vk.memory.memoryHeapCount; h++) {
		if (ctx.vk.memory.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
			devLocalBytes += ctx.vk.memory.memoryHeaps[h].size;
	}
	ctx.shared->deviceLocalVramMB = (uint32_t)(devLocalBytes >> 20);

	snprintf(ctx.shared->statusMsg, sizeof(ctx.shared->statusMsg),
		"AssetServer ready on %s (VRAM=%u MB, %u/%u BSAs indexed)",
		ctx.vk.properties.deviceName, ctx.shared->deviceLocalVramMB, loadedBsas, bsaN);
	Log("%s", ctx.shared->statusMsg);
	MemoryBarrier();
	ctx.shared->state = NVR_ASSET_STATE_READY;
	SetEvent(ctx.doneEvent);

	const HANDLE waitHandles[2] = { ctx.reqEvent, ctx.parentProc };
	std::deque<NvrAssetRequest> qCtrl, qCell, qHighTex, qLowTex;
	auto drainRing = [&]() {
		while (ctx.shared->reqTail != ctx.shared->reqHead && !ctx.shared->quit) {
			const uint32_t idx = ctx.shared->reqTail;
			const NvrAssetRequest req = ctx.shared->reqRing[idx];
			MemoryBarrier();
			ctx.shared->reqTail = (idx + 1u) & NVR_ASSET_RING_MASK;
			switch (req.op) {
				case NVR_ASSET_OP_PING:
				case NVR_ASSET_OP_UPLOAD_BUFFER:
				case NVR_ASSET_OP_LIST_SUFFIXES:
				case NVR_ASSET_OP_INIT_OUTER_BUFFERS:
				case NVR_ASSET_OP_SCAN_WORLD:
				case NVR_ASSET_OP_RELEASE:
				case NVR_ASSET_OP_SHUTDOWN:
					qCtrl.push_back(req);
					break;
				case NVR_ASSET_OP_LOAD_OUTER_TERRAIN:
				case NVR_ASSET_OP_LOAD_OUTER_CELL:
				case NVR_ASSET_OP_LOAD_OUTER_GRASS:
					qCell.push_back(req);
					break;
				case NVR_ASSET_OP_LOAD_TEXTURE:
					if (req.flags & NVR_ASSET_TEX_HIGH_PRIORITY) qHighTex.push_back(req);
					else qLowTex.push_back(req);
					break;
				default:
					break;
			}
		}
	};

	while (!ctx.shared->quit) {
		drainRing();
		if (qCtrl.empty() && qCell.empty() && qHighTex.empty() && qLowTex.empty()) {
			DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, 100);
			if (w == WAIT_OBJECT_0 + 1) break; // parent exited
			DrainReleases(ctx, false);
			continue;
		}

		while ((!qCtrl.empty() || !qCell.empty() || !qHighTex.empty() || !qLowTex.empty()) && !ctx.shared->quit) {
			drainRing();
			if (!qCtrl.empty()) {
				const NvrAssetRequest req = qCtrl.front();
				qCtrl.pop_front();
				bool pushed = false;
				switch (req.op) {
					case NVR_ASSET_OP_PING:               HandlePing(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_UPLOAD_BUFFER:      HandleUploadBuffer(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_LIST_SUFFIXES:      HandleListSuffixes(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_INIT_OUTER_BUFFERS: HandleInitOuterBuffers(ctx, req); pushed = true; break;
					case NVR_ASSET_OP_SCAN_WORLD:
						while (!qCell.empty()) {
							const NvrAssetRequest oldReq = qCell.front();
							qCell.pop_front();
							NvrAssetCompletion staleC = {};
							staleC.reqId  = oldReq.reqId;
							staleC.op     = oldReq.op;
							staleC.status = -1;
							strncpy_s(staleC.detail, sizeof(staleC.detail), "superseded by world scan", _TRUNCATE);
							PushCompletion(ctx, staleC);
						}
						HandleScanWorld(ctx, req);
						pushed = true;
						break;
					case NVR_ASSET_OP_RELEASE: {
						auto it = ctx.resources.find(req.resourceId);
						if (it != ctx.resources.end()) {
							ctx.deferredReleases.push_back(it->second);
							ctx.resources.erase(it);
						}
						break;
					}
					case NVR_ASSET_OP_SHUTDOWN:
						ctx.shared->quit = 1;
						break;
					default:
						break;
				}
				if (pushed) SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
			if (!qCell.empty()) {
				const NvrAssetRequest req = qCell.front();
				qCell.pop_front();
				const int mode = (req.op == NVR_ASSET_OP_LOAD_OUTER_TERRAIN) ? 1
				               : ((req.op == NVR_ASSET_OP_LOAD_OUTER_GRASS) ? 2 : 0);
				HandleLoadOuterCell(ctx, req, mode);
				SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
			if (!qHighTex.empty()) {
				HandleLoadTextureBatch(ctx, qHighTex);
				SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
			if (!qLowTex.empty()) {
				HandleLoadTextureBatch(ctx, qLowTex);
				SetEvent(ctx.doneEvent);
				DrainReleases(ctx, false);
				continue;
			}
		}
	}

	DrainReleases(ctx, true);
	for (auto& kv : ctx.resources) {
		if (kv.second.image)  vkDestroyImage(ctx.vk.device, kv.second.image, nullptr);
		if (kv.second.buffer) vkDestroyBuffer(ctx.vk.device, kv.second.buffer, nullptr);
		if (kv.second.memory) vkFreeMemory(ctx.vk.device, kv.second.memory, nullptr);
	}
	ctx.resources.clear();
	DestroyOuterBuffers(ctx);
	DestroyBuffer(ctx.vk, ctx.staging);
	if (ctx.cmdFence) vkDestroyFence(ctx.vk.device, ctx.cmdFence, nullptr);
	if (ctx.cmdPool)  vkDestroyCommandPool(ctx.vk.device, ctx.cmdPool, nullptr);
	if (ctx.semDone)  vkDestroySemaphore(ctx.vk.device, ctx.semDone, nullptr);
	vkDestroyDevice(ctx.vk.device, nullptr);
	vkDestroyInstance(ctx.vk.instance, nullptr);
	ctx.shared->state = NVR_ASSET_STATE_EXITED;
	SetEvent(ctx.doneEvent);
	Log("asset-server exited cleanly");
	if (g_log) fclose(g_log);
	return 0;
}

} // namespace NvrAsset
