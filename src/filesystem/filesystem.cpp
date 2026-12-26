#include "core/stdafx.h"
#include "tier1/cvar.h"
#include "filesystem/filesystem.h"
#include "pluginsystem/modsystem.h"
#include "tier1/utlbuffer.h"
#include "thirdparty/lzham/include/lzham.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

///////////////////////////////////////////////////////////////////////////////
CFileSystem_Stdio** g_pFullFileSystem  = nullptr;
CFileSystem_Stdio* g_pFileSystem_Stdio = nullptr;

static ConVar fs_fast_zip_eocd("fs_fast_zip_eocd", "1", FCVAR_RELEASE,
	"Scan ZIP End-Of-Central-Directory in 64KB chunks instead of 1 byte per VPK read during BSP mount.");
static ConVar fs_fast_vpk_read("fs_fast_vpk_read", "1", FCVAR_RELEASE,
	"Use direct overlapped I/O and multi-threaded LZHAM decompression for VPK reads (dramatically speeds up map loads).");
static ConVar fs_fast_vpk_threads("fs_fast_vpk_threads", "0", FCVAR_RELEASE,
	"Worker thread count for parallel multi-chunk VPK decompression (0=auto up to 16, max 24).", true, 0.0f, true, 24.0f);

CFileSystem_Stdio* FileSystem()
{
	return g_pFileSystem_Stdio;
}

bool FileSystem_ReadFile(IBaseFileSystem* fileSystem, const char* fileName, const char* pathID,
	CUtlBuffer& buffer, ssize_t maxBytes, ptrdiff_t startingByte, FSAllocFunc_t allocator)
{
	std::string cached;
	if ((pathID && V_stricmp(pathID, "GAME")) || !ModSystem()->GetCachedCharacterPdef(fileName, cached))
		return CBaseFileSystem__ReadFile(fileSystem, fileName, pathID, buffer, maxBytes, startingByte, allocator);
	size_t count = 0;
	if (!ModCharacters::PdefReadRange(cached.size(), maxBytes, startingByte, count))
		return false;
	if (allocator)
	{
		void* const data = allocator(fileName, static_cast<unsigned int>(count + 1));
		if (!data) return false;
		buffer.SetExternalBuffer(data, static_cast<ssize_t>(count + 1), 0, buffer.GetFlags() & ~CUtlBuffer::EXTERNAL_GROWABLE);
	}
	buffer.Put(cached.data() + startingByte, static_cast<ssize_t>(count));
	Msg(eDLL_T::ENGINE, "Mod characters: served cached pdef '%s' (%zu bytes).\n", fileName, count);
	return buffer.IsValid();
}

//=============================================================================
// Parallel Overlapped-I/O + Multi-Core LZHAM VPK Reader
// Eliminates the engine's single-threaded 1-chunk-in-flight VPK I/O bottleneck,
// 16-slot cache clamp, Sleep(1) stalls, and 1-core LZHAM decompression during
// .bsp_lump precaching, .nm NavMesh loading, and client asset VPK streaming.
//=============================================================================
namespace
{
	struct VpkFileHandle
	{
		HANDLE hFile = INVALID_HANDLE_VALUE;
		~VpkFileHandle()
		{
			if (hFile != INVALID_HANDLE_VALUE)
				CloseHandle(hFile);
		}
	};

	struct VpkThreadScratch
	{
		HANDLE hEvent = nullptr;
		lzham_decompress_state_ptr lzhamState = nullptr;
		std::vector<uint8_t> compBuf;
		std::vector<uint8_t> decompBuf;

		HANDLE EnsureEvent()
		{
			if (!hEvent)
				hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			return hEvent;
		}

		~VpkThreadScratch()
		{
			if (lzhamState)
			{
				lzham_decompress_deinit(lzhamState);
				lzhamState = nullptr;
			}
			if (hEvent)
			{
				CloseHandle(hEvent);
				hEvent = nullptr;
			}
		}
	};

	static VpkThreadScratch& GetThreadScratch()
	{
		thread_local VpkThreadScratch s_scratch;
		return s_scratch;
	}

	static bool ReadFileExactOverlapped(HANDLE hFile, uint64_t offset, void* dst, uint64_t size, HANDLE hEvent)
	{
		if (!hEvent)
			return false;

		uint8_t* out = reinterpret_cast<uint8_t*>(dst);
		uint64_t remaining = size;
		uint64_t curOff = offset;

		while (remaining > 0)
		{
			const DWORD toRead = (remaining > 0x40000000ull) ? 0x40000000u : static_cast<DWORD>(remaining);
			ResetEvent(hEvent);

			OVERLAPPED ov{};
			ov.Offset = static_cast<DWORD>(curOff & 0xFFFFFFFFull);
			ov.OffsetHigh = static_cast<DWORD>(curOff >> 32);
			ov.hEvent = hEvent;

			DWORD bytesRead = 0;
			const BOOL ok = ReadFile(hFile, out, toRead, &bytesRead, &ov);
			if (!ok)
			{
				const DWORD err = GetLastError();
				if (err != ERROR_IO_PENDING)
					return false;
				if (!GetOverlappedResult(hFile, &ov, &bytesRead, TRUE))
					return false;
			}

			if (bytesRead == 0)
				return false;

			out += bytesRead;
			curOff += bytesRead;
			remaining -= bytesRead;
		}

		return true;
	}

	static bool DecompressVpkChunkLzham(
		VpkThreadScratch& scratch,
		const uint8_t* compData, size_t compSize,
		uint8_t* outData, size_t uncompSize)
	{
		lzham_decompress_params params{};
		params.m_struct_size = sizeof(lzham_decompress_params);
		params.m_dict_size_log2 = 20; // VPK_DICT_SIZE
		params.m_decompress_flags = LZHAM_DECOMP_FLAG_OUTPUT_UNBUFFERED;

		if (!scratch.lzhamState)
		{
			scratch.lzhamState = lzham_decompress_init(&params);
			if (!scratch.lzhamState)
				return false;
		}
		else
		{
			lzham_decompress_state_ptr re = lzham_decompress_reinit(scratch.lzhamState, &params);
			if (!re)
			{
				lzham_decompress_deinit(scratch.lzhamState);
				scratch.lzhamState = lzham_decompress_init(&params);
				if (!scratch.lzhamState)
					return false;
			}
			else
			{
				scratch.lzhamState = re;
			}
		}

		size_t inLen = compSize;
		size_t outLen = uncompSize;
		const lzham_decompress_status_t st = lzham_decompress(
			scratch.lzhamState, compData, &inLen, outData, &outLen, /*no_more_input=*/1);
		return (st == LZHAM_DECOMP_STATUS_SUCCESS && outLen == uncompSize);
	}

	// Reference-counted overlapped archive handle cache (race-free LRU up to 64 handles)
	class CVpkHandleCache
	{
	public:
		std::shared_ptr<VpkFileHandle> GetOrOpen(const std::string& path)
		{
			{
				AcquireSRWLockShared(&m_lock);
				auto it = m_map.find(path);
				if (it != m_map.end())
				{
					auto h = it->second.handle;
					ReleaseSRWLockShared(&m_lock);
					return h;
				}
				ReleaseSRWLockShared(&m_lock);
			}

			// Open outside lock so slow disk opens don't stall other readers
			HANDLE raw = CreateFileA(
				path.c_str(),
				GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr,
				OPEN_EXISTING,
				FILE_FLAG_OVERLAPPED | FILE_FLAG_RANDOM_ACCESS,
				nullptr);
			if (raw == INVALID_HANDLE_VALUE)
				return nullptr;

			auto wrapped = std::make_shared<VpkFileHandle>();
			wrapped->hFile = raw;

			AcquireSRWLockExclusive(&m_lock);
			auto it = m_map.find(path);
			if (it != m_map.end())
			{
				auto existing = it->second.handle;
				it->second.tick = ++m_tick;
				ReleaseSRWLockExclusive(&m_lock);
				return existing;
			}

			if (m_map.size() >= 64)
			{
				auto oldest = m_map.begin();
				for (auto cur = m_map.begin(); cur != m_map.end(); ++cur)
				{
					if (cur->second.tick < oldest->second.tick)
						oldest = cur;
				}
				m_map.erase(oldest);
			}

			m_map.emplace(path, Entry{ wrapped, ++m_tick });
			ReleaseSRWLockExclusive(&m_lock);
			return wrapped;
		}

		void Clear()
		{
			AcquireSRWLockExclusive(&m_lock);
			m_map.clear();
			ReleaseSRWLockExclusive(&m_lock);
		}

	private:
		struct Entry
		{
			std::shared_ptr<VpkFileHandle> handle;
			uint64_t tick = 0;
		};
		SRWLOCK m_lock = SRWLOCK_INIT;
		std::unordered_map<std::string, Entry> m_map;
		uint64_t m_tick = 0;
	};

	// Small 16-slot LRU cache ONLY for partial reads of compressed chunks
	// (prevents re-decompressing the same 1MB chunk on sequential 4KB reads;
	// whole-chunk reads bypass this cache completely!)
	class CVpkPartialChunkCache
	{
	public:
		bool TryCopySlice(const std::string& path, uint64_t archiveOffset, uint64_t compressedSize,
			uint64_t uncompressedSize, uint64_t sliceStart, uint64_t copyLen, uint8_t* dst)
		{
			std::lock_guard<std::mutex> lk(m_mtx);
			for (auto& e : m_entries)
			{
				if (e.archiveOffset == archiveOffset &&
					e.compressedSize == compressedSize &&
					e.uncompressedSize == uncompressedSize &&
					e.path == path)
				{
					e.tick = ++m_tick;
					memcpy(dst, e.data.data() + sliceStart, static_cast<size_t>(copyLen));
					return true;
				}
			}
			return false;
		}

		void Store(const std::string& path, uint64_t archiveOffset, uint64_t compressedSize,
			uint64_t uncompressedSize, const uint8_t* decompData)
		{
			if (uncompressedSize > 2ull * 1024ull * 1024ull)
				return;

			std::lock_guard<std::mutex> lk(m_mtx);
			for (auto& e : m_entries)
			{
				if (e.archiveOffset == archiveOffset &&
					e.compressedSize == compressedSize &&
					e.uncompressedSize == uncompressedSize &&
					e.path == path)
				{
					e.tick = ++m_tick;
					return;
				}
			}

			if (m_entries.size() < 16)
			{
				m_entries.emplace_back();
				auto& e = m_entries.back();
				e.path = path;
				e.archiveOffset = archiveOffset;
				e.compressedSize = compressedSize;
				e.uncompressedSize = uncompressedSize;
				e.tick = ++m_tick;
				e.data.assign(decompData, decompData + uncompressedSize);
			}
			else
			{
				size_t oldestIdx = 0;
				for (size_t i = 1; i < m_entries.size(); ++i)
				{
					if (m_entries[i].tick < m_entries[oldestIdx].tick)
						oldestIdx = i;
				}
				auto& e = m_entries[oldestIdx];
				e.path = path;
				e.archiveOffset = archiveOffset;
				e.compressedSize = compressedSize;
				e.uncompressedSize = uncompressedSize;
				e.tick = ++m_tick;
				e.data.assign(decompData, decompData + uncompressedSize);
			}
		}

		void Clear()
		{
			std::lock_guard<std::mutex> lk(m_mtx);
			m_entries.clear();
		}

	private:
		struct Entry
		{
			std::string path;
			uint64_t archiveOffset = 0;
			uint64_t compressedSize = 0;
			uint64_t uncompressedSize = 0;
			uint64_t tick = 0;
			std::vector<uint8_t> data;
		};
		std::mutex m_mtx;
		std::vector<Entry> m_entries;
		uint64_t m_tick = 0;
	};

	struct VpkChunkTask
	{
		uint64_t archiveOffset;
		uint64_t compressedSize;
		uint64_t uncompressedSize;
		uint64_t sliceStart; // offset within this uncompressed chunk
		uint64_t copyLen;    // bytes to copy to dst
		uint64_t dstOffset;  // offset within caller's outBuf
	};

	struct VpkBatch
	{
		HANDLE hFile = INVALID_HANDLE_VALUE;
		const std::string* archivePath = nullptr;
		uint8_t* outBuf = nullptr;
		const VpkChunkTask* tasks = nullptr;
		size_t taskCount = 0;
		std::atomic<size_t> nextIdx{ 0 };
		std::atomic<size_t> doneCount{ 0 };
		std::atomic<bool> failed{ false };
		std::mutex doneMtx;
		std::condition_variable doneCv;
	};

	static CVpkHandleCache g_vpkHandleCache;
	static CVpkPartialChunkCache g_vpkPartialCache;

	static bool ExecuteVpkChunkTask(HANDLE hFile, const std::string& archivePath, uint8_t* outBuf, const VpkChunkTask& task)
	{
		VpkThreadScratch& scratch = GetThreadScratch();
		HANDLE hEvent = scratch.EnsureEvent();
		if (!hEvent)
			return false;

		// Uncompressed chunk: read ONLY the exact needed byte slice straight into outBuf!
		if (task.compressedSize == task.uncompressedSize)
		{
			return ReadFileExactOverlapped(
				hFile,
				task.archiveOffset + task.sliceStart,
				outBuf + task.dstOffset,
				task.copyLen,
				hEvent);
		}

		const bool isFullChunk = (task.sliceStart == 0 && task.copyLen == task.uncompressedSize);

		// Partial compressed chunk: check 16-slot LRU cache first!
		if (!isFullChunk)
		{
			if (g_vpkPartialCache.TryCopySlice(
				archivePath, task.archiveOffset, task.compressedSize,
				task.uncompressedSize, task.sliceStart, task.copyLen, outBuf + task.dstOffset))
			{
				return true;
			}
		}

		// Read compressed chunk into reusable thread-local buffer
		if (scratch.compBuf.size() < task.compressedSize)
			scratch.compBuf.resize(static_cast<size_t>(task.compressedSize));

		if (!ReadFileExactOverlapped(hFile, task.archiveOffset, scratch.compBuf.data(), task.compressedSize, hEvent))
			return false;

		if (isFullChunk)
		{
			// Full chunk: decompress directly into caller's destination buffer (zero extra copy!)
			return DecompressVpkChunkLzham(
				scratch,
				scratch.compBuf.data(), static_cast<size_t>(task.compressedSize),
				outBuf + task.dstOffset, static_cast<size_t>(task.uncompressedSize));
		}

		// Partial chunk: decompress into thread-local buffer, cache it, and copy slice
		if (scratch.decompBuf.size() < task.uncompressedSize)
			scratch.decompBuf.resize(static_cast<size_t>(task.uncompressedSize));

		if (!DecompressVpkChunkLzham(
			scratch,
			scratch.compBuf.data(), static_cast<size_t>(task.compressedSize),
			scratch.decompBuf.data(), static_cast<size_t>(task.uncompressedSize)))
		{
			return false;
		}

		g_vpkPartialCache.Store(
			archivePath, task.archiveOffset, task.compressedSize,
			task.uncompressedSize, scratch.decompBuf.data());
		memcpy(outBuf + task.dstOffset, scratch.decompBuf.data() + task.sliceStart, static_cast<size_t>(task.copyLen));
		return true;
	}

	// Lightweight persistent worker pool (sleeps on CV when idle -> 0.0% idle CPU)
	class CVpkWorkerPool
	{
	public:
		void EnsureStarted()
		{
			if (m_started.load(std::memory_order_acquire))
				return;

			std::lock_guard<std::mutex> lk(m_mtx);
			if (m_started.load(std::memory_order_relaxed))
				return;

			int desired = fs_fast_vpk_threads.GetInt();
			if (desired <= 0)
			{
				const unsigned hc = std::thread::hardware_concurrency();
				desired = (hc > 2) ? static_cast<int>((std::min)(hc - 1, 16u)) : 2;
			}
			desired = (std::max)(1, (std::min)(desired, 24));

			m_stopping = false;
			m_workers.reserve(static_cast<size_t>(desired));
			for (int i = 0; i < desired; ++i)
			{
				m_workers.emplace_back([this]() { WorkerLoop(); });
			}
			m_started.store(true, std::memory_order_release);
		}

		bool RunBatch(VpkBatch& batch)
		{
			EnsureStarted();

			{
				std::lock_guard<std::mutex> lk(m_mtx);
				if (!m_stopping)
					m_activeBatches.push_back(&batch);
			}
			m_cv.notify_all();

			// Calling thread actively steals chunks from its own batch too (prevents deadlock & maximizes throughput)
			ProcessBatchUntilEmpty(batch);

			// Unlink batch before waiting so no new worker can ever see it once nextIdx >= taskCount
			{
				std::lock_guard<std::mutex> lk(m_mtx);
				auto it = std::find(m_activeBatches.begin(), m_activeBatches.end(), &batch);
				if (it != m_activeBatches.end())
					m_activeBatches.erase(it);
			}

			// Wait for any worker still finishing an already-claimed chunk of this batch
			if (batch.doneCount.load(std::memory_order_acquire) < batch.taskCount)
			{
				std::unique_lock<std::mutex> dlk(batch.doneMtx);
				batch.doneCv.wait(dlk, [&batch]() {
					return batch.doneCount.load(std::memory_order_acquire) >= batch.taskCount;
				});
			}

			return !batch.failed.load(std::memory_order_acquire);
		}

		void Shutdown()
		{
			std::vector<std::thread> toJoin;
			{
				std::lock_guard<std::mutex> lk(m_mtx);
				if (!m_started.load(std::memory_order_relaxed))
					return;
				m_stopping = true;
				toJoin.swap(m_workers);
				m_started.store(false, std::memory_order_release);
			}
			m_cv.notify_all();
			for (auto& t : toJoin)
			{
				if (t.joinable())
					t.join();
			}
		}

	private:
		static void ProcessBatchUntilEmpty(VpkBatch& batch)
		{
			while (true)
			{
				const size_t idx = batch.nextIdx.fetch_add(1, std::memory_order_acq_rel);
				if (idx >= batch.taskCount)
					break;

				if (!batch.failed.load(std::memory_order_relaxed))
				{
					if (!ExecuteVpkChunkTask(batch.hFile, *batch.archivePath, batch.outBuf, batch.tasks[idx]))
						batch.failed.store(true, std::memory_order_release);
				}

				const size_t done = batch.doneCount.fetch_add(1, std::memory_order_acq_rel) + 1;
				if (done >= batch.taskCount)
				{
					std::lock_guard<std::mutex> dlk(batch.doneMtx);
					batch.doneCv.notify_all();
				}
			}
		}

		void WorkerLoop()
		{
			while (true)
			{
				VpkBatch* pBatch = nullptr;
				size_t claimedIdx = 0;
				{
					std::unique_lock<std::mutex> lk(m_mtx);
					m_cv.wait(lk, [this]() {
						if (m_stopping)
							return true;
						for (VpkBatch* b : m_activeBatches)
						{
							if (b->nextIdx.load(std::memory_order_relaxed) < b->taskCount)
								return true;
						}
						return false;
					});

					if (m_stopping)
						return;

					// Claim chunk index INSIDE m_mtx so pBatch is guaranteed alive until doneCount == taskCount!
					for (VpkBatch* b : m_activeBatches)
					{
						const size_t idx = b->nextIdx.fetch_add(1, std::memory_order_acq_rel);
						if (idx < b->taskCount)
						{
							pBatch = b;
							claimedIdx = idx;
							break;
						}
					}
				}

				if (pBatch)
				{
					if (!pBatch->failed.load(std::memory_order_relaxed))
					{
						if (!ExecuteVpkChunkTask(pBatch->hFile, *pBatch->archivePath, pBatch->outBuf, pBatch->tasks[claimedIdx]))
							pBatch->failed.store(true, std::memory_order_release);
					}

					const size_t done = pBatch->doneCount.fetch_add(1, std::memory_order_acq_rel) + 1;
					if (done >= pBatch->taskCount)
					{
						std::lock_guard<std::mutex> dlk(pBatch->doneMtx);
						pBatch->doneCv.notify_all();
					}
				}
			}
		}

		std::atomic<bool> m_started{ false };
		std::mutex m_mtx;
		std::condition_variable m_cv;
		bool m_stopping = false;
		std::vector<std::thread> m_workers;
		std::deque<VpkBatch*> m_activeBatches;
	};

	static CVpkWorkerPool g_vpkWorkerPool;
}

//-----------------------------------------------------------------------------
// Purpose: Direct overlapped-I/O + parallel multi-core LZHAM VPK_ReadFile hook.
//          Exact 1:1 contract with engine VPK_ReadFile (0x140398180) in both
//          r5apex_ds.exe and r5apex.exe, with automatic fallback on any error.
//-----------------------------------------------------------------------------
static int64_t Hk_VPK_ReadFile(
	void* pPack,
	void* pVpkCache,
	uint8_t* pHandle,
	uint64_t bytesToRead,
	void* pOutBufOrCtx,
	void* (*pAllocCb)(void*))
{
	if (!fs_fast_vpk_read.GetBool() || !pPack || !pVpkCache || !pHandle || bytesToRead == 0)
		return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, pOutBufOrCtx, pAllocCb);

	// Mirror engine shutdown flag check at pVpkCache + 0x38
	if (*reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(pVpkCache) + 0x38) != 0)
		return -1;

	const uint32_t archiveIdx = *reinterpret_cast<const uint32_t*>(pHandle + 0x00);
	const char* const packPrefix = reinterpret_cast<const char*>(pPack) + 5;
	const uint8_t* const pEntryHeader = *reinterpret_cast<uint8_t* const*>(pHandle + 0x38);
	if (archiveIdx >= 0x200u || !packPrefix[0] || !pEntryHeader)
		return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, pOutBufOrCtx, pAllocCb);

	const uint64_t fileSize = *reinterpret_cast<const uint64_t*>(pHandle + 0x10);
	const uint64_t startPos = *reinterpret_cast<const uint64_t*>(pHandle + 0x18);
	if (static_cast<int64_t>(fileSize) <= static_cast<int64_t>(startPos))
		return 0;

	const uint64_t avail = fileSize - startPos;
	const uint64_t readLen = (bytesToRead >= avail) ? avail : bytesToRead;
	if (readLen == 0)
		return 0;

	const uint64_t endPos = startPos + readLen;

	// Walk VPK chunk descriptors at pEntryHeader + 6 (stride 0x20, terminated by uint16_t 0xFFFF)
	VpkChunkTask stackTasks[64];
	std::vector<VpkChunkTask> heapTasks;
	size_t taskCount = 0;

	uint64_t chunkFilePos = 0;
	const uint8_t* pChunk = pEntryHeader + 6;
	uint64_t coveredBytes = 0;

	while (*reinterpret_cast<const uint16_t*>(pChunk) != 0xFFFFu)
	{
		const uint64_t archiveOffset = *reinterpret_cast<const uint64_t*>(pChunk + 0x08);
		const uint64_t compSize = *reinterpret_cast<const uint64_t*>(pChunk + 0x10);
		const uint64_t uncompSize = *reinterpret_cast<const uint64_t*>(pChunk + 0x18);
		pChunk += 0x20;

		if (uncompSize == 0 || compSize > uncompSize || uncompSize > 64ull * 1024ull * 1024ull)
			return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, pOutBufOrCtx, pAllocCb);

		const uint64_t chunkEnd = chunkFilePos + uncompSize;
		if (chunkEnd > startPos && chunkFilePos < endPos)
		{
			const uint64_t sliceAbsStart = (chunkFilePos > startPos) ? chunkFilePos : startPos;
			const uint64_t sliceAbsEnd = (chunkEnd < endPos) ? chunkEnd : endPos;
			const uint64_t copyLen = sliceAbsEnd - sliceAbsStart;

			VpkChunkTask t{};
			t.archiveOffset = archiveOffset;
			t.compressedSize = compSize;
			t.uncompressedSize = uncompSize;
			t.sliceStart = sliceAbsStart - chunkFilePos;
			t.copyLen = copyLen;
			t.dstOffset = sliceAbsStart - startPos;

			if (heapTasks.empty() && taskCount < 64)
			{
				stackTasks[taskCount++] = t;
			}
			else
			{
				if (heapTasks.empty())
					heapTasks.assign(stackTasks, stackTasks + taskCount);
				heapTasks.push_back(t);
				taskCount = heapTasks.size();
			}
			coveredBytes += copyLen;
		}

		chunkFilePos = chunkEnd;
		if (chunkFilePos >= endPos)
			break;
	}

	if (taskCount == 0 || coveredBytes != readLen)
		return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, pOutBufOrCtx, pAllocCb);

	char archivePathBuf[MAX_PATH];
	const int pathLen = snprintf(archivePathBuf, sizeof(archivePathBuf), "%s_%03u.vpk", packPrefix, archiveIdx);
	if (pathLen <= 0 || pathLen >= static_cast<int>(sizeof(archivePathBuf)))
		return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, pOutBufOrCtx, pAllocCb);

	const std::string archivePath(archivePathBuf, static_cast<size_t>(pathLen));
	auto hArchive = g_vpkHandleCache.GetOrOpen(archivePath);
	if (!hArchive || hArchive->hFile == INVALID_HANDLE_VALUE)
		return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, pOutBufOrCtx, pAllocCb);

	// Resolve destination buffer (call pAllocCb at most once, mirroring engine)
	uint8_t* outBuf = pAllocCb
		? reinterpret_cast<uint8_t*>(pAllocCb(pOutBufOrCtx))
		: reinterpret_cast<uint8_t*>(pOutBufOrCtx);
	if (!outBuf)
		return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, pOutBufOrCtx, pAllocCb);

	// Advance cursor before reading (mirrors 0x140398180)
	*reinterpret_cast<uint64_t*>(pHandle + 0x18) = endPos;

	const VpkChunkTask* tasks = heapTasks.empty() ? stackTasks : heapTasks.data();
	bool ok = false;

	if (taskCount == 1)
	{
		ok = ExecuteVpkChunkTask(hArchive->hFile, archivePath, outBuf, tasks[0]);
	}
	else
	{
		VpkBatch batch;
		batch.hFile = hArchive->hFile;
		batch.archivePath = &archivePath;
		batch.outBuf = outBuf;
		batch.tasks = tasks;
		batch.taskCount = taskCount;
		ok = g_vpkWorkerPool.RunBatch(batch);
	}

	if (!ok)
	{
		// Restore cursor and let engine's original VPK_ReadFile handle recovery
		*reinterpret_cast<uint64_t*>(pHandle + 0x18) = startPos;
		return v_VPK_ReadFile(pPack, pVpkCache, pHandle, bytesToRead, outBuf, nullptr);
	}

	uint64_t retBytes = readLen;
	const uint8_t isTextMode = *(pHandle + 0x40);
	if (isTextMode != 0)
	{
		// Exact match with engine CRLF -> LF stripping in text mode
		uint8_t prev = 0;
		uint8_t* src = outBuf;
		uint8_t* dst = outBuf;
		for (uint64_t i = 0; i < readLen; ++i)
		{
			const uint8_t b = *src++;
			if (prev == '\r' && b == '\n')
			{
				--dst;
				--retBytes;
			}
			prev = b;
			*dst++ = b;
		}
	}

	return static_cast<int64_t>(retBytes);
}

//-----------------------------------------------------------------------------
// Purpose: Eliminates the ~8.8s map load stall where CZipPackFile::Prepare
//          scans backwards for ZIP EOCD ('PK\x05\x06') 1 byte at a time via
//          ReadFromPack -> VPK_ReadFile -> Sleep(1). Reading in 64KB chunks
//          finds the exact same EOCD offset (or confirms absence) in <1ms.
//-----------------------------------------------------------------------------
static bool Hk_CZipPackFile_Prepare(void* thisp, int64_t fileLen, int64_t fileOfs)
{
	if (!fs_fast_zip_eocd.GetBool() || !thisp || fileLen < 22)
		return v_CZipPackFile_Prepare(thisp, fileLen, fileOfs);

	using ReadFromPack_t = int64_t(*)(void* thisp, int32_t nIndex, void* buffer, int64_t nDestSize, int64_t nBytes, int64_t nOffset);
	void** const vtable = *reinterpret_cast<void***>(thisp);
	const auto fnReadFromPack = reinterpret_cast<ReadFromPack_t>(vtable[5]);

	// Mirror CZipPackFile::Prepare's field setup before calling ReadFromPack (slot 5)
	uint32_t* const pFlags = reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(thisp) + 0x140);
	int64_t* const pFileOffset = reinterpret_cast<int64_t*>(reinterpret_cast<uint8_t*>(thisp) + 0x40);
	int64_t* const pFileLength = reinterpret_cast<int64_t*>(reinterpret_cast<uint8_t*>(thisp) + 0xD0);

	*pFlags &= ~3u;
	*pFileLength = fileLen;
	*pFileOffset = fileOfs;

	constexpr int64_t kEocdSize = 22;
	constexpr int64_t kChunkStep = 65536;
	constexpr int64_t kBufSize = kChunkStep + kEocdSize;
	uint8_t chunkBuf[kBufSize];

	int64_t searchEnd = fileLen;
	int64_t foundEocdOffset = -1;

	while (searchEnd >= kEocdSize)
	{
		const int64_t chunkStart = (searchEnd > kBufSize) ? (searchEnd - kBufSize) : 0;
		const int64_t chunkLen = searchEnd - chunkStart;

		const int64_t bytesRead = fnReadFromPack(thisp, -1, chunkBuf, -1, chunkLen, chunkStart);
		if (bytesRead >= kEocdSize)
		{
			const int64_t maxRel = bytesRead - kEocdSize;
			for (int64_t rel = maxRel; rel >= 0; --rel)
			{
				uint32_t sig = 0;
				memcpy(&sig, chunkBuf + rel, sizeof(sig));
				if (sig == 0x06054b50u)
				{
					foundEocdOffset = chunkStart + rel;
					break;
				}
			}
			if (foundEocdOffset >= 0)
				break;
		}

		if (chunkStart == 0)
			break;

		// Overlap by (kEocdSize - 1) bytes so an EOCD spanning a chunk boundary is never missed
		searchEnd = chunkStart + (kEocdSize - 1);
	}

	if (foundEocdOffset < 0)
		return false;

	// Pass exact effective length so original Prepare matches EOCD on its very first ReadFromPack call
	const bool ok = v_CZipPackFile_Prepare(thisp, foundEocdOffset + kEocdSize, fileOfs);
	*pFileLength = fileLen;
	return ok;
}

void VFileSystem_Stdio::Detour(const bool bAttach) const
{
	if (!bAttach)
	{
		g_vpkWorkerPool.Shutdown();
		g_vpkPartialCache.Clear();
		g_vpkHandleCache.Clear();
	}

	DetourSetup(&CBaseFileSystem__ReadFile, &FileSystem_ReadFile, bAttach);
	if (v_CZipPackFile_Prepare)
		DetourSetup(&v_CZipPackFile_Prepare, &Hk_CZipPackFile_Prepare, bAttach);
	if (v_VPK_ReadFile)
		DetourSetup(&v_VPK_ReadFile, &Hk_VPK_ReadFile, bAttach);
}
