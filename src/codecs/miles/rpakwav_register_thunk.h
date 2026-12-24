#pragma once
#include <cstdint>
#include <cstring>

//-----------------------------------------------------------------------------
// The engine was built with link-time code generation, so callers of its small
// sound functions keep live values in volatile registers those functions never
// write. A dozen callers of the event name lookup hold the time offset, volume
// or entity index in xmm0, xmm2 or r11 across the call. A C++ hook overwrites
// them, which gives stock sounds a random start time, so weapon fire goes quiet
// or cuts out.
//
// Each thunk keeps xmm0-xmm5 and r11 around the hook. It also passes the return
// address as the third argument. The result in rax is left alone.
//-----------------------------------------------------------------------------
constexpr size_t REGISTER_THUNK_SIZE = 160;

// Writes one thunk to 'out' and returns its length.
inline size_t RegisterThunk_Write(uint8_t* const out, const void* const hook)
{
	size_t n = 0;
	const auto put = [&](const std::initializer_list<uint8_t> bytes) { for (const uint8_t b : bytes) out[n++] = b; };
	const auto vectors = [&](const uint8_t opcode)
	{
		for (uint8_t i = 0; i < 6; ++i) // movups [rsp+20h+i*10h], xmm(i) or the reverse.
			put({ 0x0F, opcode, uint8_t(0x44 | (i << 3)), 0x24, uint8_t(0x20 + i * 0x10) });
	};
	put({ 0x48, 0x81, 0xEC, 0x98, 0, 0, 0 });          // sub rsp, 98h
	vectors(0x11);
	put({ 0x4C, 0x89, 0x9C, 0x24, 0x80, 0, 0, 0 });    // mov [rsp+80h], r11
	put({ 0x4C, 0x8B, 0x84, 0x24, 0x98, 0, 0, 0 });    // mov r8, [rsp+98h]
	put({ 0x48, 0xB8 });                               // mov rax, hook
	std::memcpy(out + n, &hook, sizeof(hook));
	n += sizeof(hook);
	put({ 0xFF, 0xD0 });                               // call rax
	put({ 0x4C, 0x8B, 0x9C, 0x24, 0x80, 0, 0, 0 });    // mov r11, [rsp+80h]
	vectors(0x10);
	put({ 0x48, 0x81, 0xC4, 0x98, 0, 0, 0, 0xC3 });    // add rsp, 98h; ret
	return n;
}

// Builds thunks for 'count' hooks into 'thunks'. They live until the process ends.
inline bool RegisterThunk_Create(const void* const* const hooks, void** const thunks, const size_t count)
{
	constexpr size_t pageSize = 4096;
	// sub rsp, 98h is seven bytes and allocates 13h slots.
	constexpr uint8_t unwind[] = { 1, 7, 2, 0, 7, 0x01, 0x13, 0 };
	const size_t codeStart = (count * sizeof(RUNTIME_FUNCTION) + sizeof(unwind) + 15) & ~size_t(15);
	if (codeStart + count * REGISTER_THUNK_SIZE > pageSize)
		return false;

	uint8_t* const page = static_cast<uint8_t*>(VirtualAlloc(nullptr, pageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
	if (!page)
		return false;

	RUNTIME_FUNCTION* const table = reinterpret_cast<RUNTIME_FUNCTION*>(page);
	const DWORD unwindAt = static_cast<DWORD>(count * sizeof(RUNTIME_FUNCTION));
	std::memcpy(page + unwindAt, unwind, sizeof(unwind));
	for (size_t i = 0; i < count; ++i)
	{
		const DWORD start = static_cast<DWORD>(codeStart + i * REGISTER_THUNK_SIZE);
		const size_t length = RegisterThunk_Write(page + start, hooks[i]);
		table[i].BeginAddress = start;
		table[i].EndAddress = start + static_cast<DWORD>(length);
		table[i].UnwindData = unwindAt;
		thunks[i] = page + start;
	}

	DWORD old;
	if (!VirtualProtect(page, pageSize, PAGE_EXECUTE_READ, &old))
	{
		VirtualFree(page, 0, MEM_RELEASE);
		return false;
	}
	FlushInstructionCache(GetCurrentProcess(), page, pageSize);
	RtlAddFunctionTable(table, static_cast<DWORD>(count), reinterpret_cast<DWORD64>(page));
	return true;
}
