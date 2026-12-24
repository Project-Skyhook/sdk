//=============================================================================//
//
// Purpose: lets the survival backpack hold loot types up to 511
//
// The engine packs every backpack slot into 16 bits: the loot type in the low
// byte, the count in the high byte. A loot table with more than 256 rows wraps,
// and the item turns into a different one the moment it is picked up.
//
// The count's highest bit now carries the type's ninth bit. Slots with a type
// below 256 and a count below 128 are stored exactly as before, so they still
// read correctly on a client or server without this change.
//
// Counts above 127 raise the engine's own "Invalid item count" script error.
//
//=============================================================================//
#ifndef INVENTORY_CAPACITY_SDK_H
#define INVENTORY_CAPACITY_SDK_H

// Unpacks one slot: bx = type, [rbp+31h] = count, zero flag set if empty.
inline bool InventoryCapacity_PatchReader(const CMemory reader, const ptrdiff_t unpack, const ptrdiff_t type)
{
	if (!reader
		|| !reader.Offset(unpack).CheckOpCodes({ 0x0F, 0xB7, 0xC3, 0x66, 0x89, 0x5D, 0x30, 0x66, 0xC1, 0xE8, 0x08, 0x84, 0xC0 })
		|| !reader.Offset(type).CheckOpCodes({ 0x0F, 0xB6, 0xC3 }))
		return false;

	reader.Offset(unpack).Patch({
		0x66, 0x89, 0x5D, 0x30, // mov [rbp+30h], bx
		0xC0, 0xEF, 0x07,       // shr bh, 7
		0x80, 0x65, 0x31, 0x7F, // and byte ptr [rbp+31h], 7Fh
		0x66, 0x90 });
	reader.Offset(type).Patch({ 0x0F, 0xB7, 0xC3 }); // movzx eax, bl --> bx
	return true;
}

inline void InventoryCapacity_Patch()
{
#ifndef DEDICATED
	const CMemory clientGet = Module_FindPattern(g_GameDll, "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 20 55 41 56 41 57 48 8B EC 48 83 EC 50 48 8B FA 48 8B D9 48 8B CF 33 D2 E8 ?? ?? ?? ?? 45 33 FF 4C 8D B3 E4 22 00 00");
	if (!InventoryCapacity_PatchReader(clientGet, 0x44, 0xBF))
		Warning(eDLL_T::CLIENT, "Backpack loot types stay limited to 255 on the client\n");
#endif // !DEDICATED

#ifndef CLIENT_DLL
	const CMemory serverGet = Module_FindPattern(g_GameDll, "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 20 55 41 56 41 57 48 8B EC 48 83 EC 50 48 8B FA 4C 8B F1 48 8B CF 33 D2 E8 ?? ?? ?? ?? 45 33 FF 41 8B F7 48 63 C6 41 0F B7 9C 46");
	const CMemory serverSet = Module_FindPattern(g_GameDll, "40 53 41 54 41 55 41 56 41 57 48 83 EC 30 45 33 ED 48 8B DA 45 8B C5 4C 8B F1");

	// The writer only changes together with its reader.
	if (!serverSet
		|| !serverSet.Offset(0x3F9).CheckOpCodes({ 0x85, 0xFF, 0x0F, 0x88, 0x97, 0x00, 0x00, 0x00, 0x4C, 0x63, 0xC5, 0x47, 0x38, 0xAC, 0x46, 0xAD, 0x5F, 0x00, 0x00, 0x75, 0x6D })
		|| !serverSet.Offset(0x433).CheckOpCodes({ 0xBA, 0x02, 0x00, 0x00, 0x00, 0x43, 0x88, 0xB4, 0x46, 0xAC, 0x5F, 0x00, 0x00, 0x48, 0x8B, 0xCB, 0x43, 0x88, 0xBC, 0x46, 0xAD, 0x5F, 0x00, 0x00 })
		|| !InventoryCapacity_PatchReader(serverGet, 0x3D, 0xB8))
	{
		Warning(eDLL_T::SERVER, "Backpack loot types stay limited to 255 on the server\n");
		return;
	}

	serverSet.Offset(0x3F9).Patch({
		0x83, 0xFF, 0x7F,                               // cmp edi, 7Fh
		0x0F, 0x87, 0x96, 0x00, 0x00, 0x00,             // ja  invalid count
		0x45, 0x38, 0xAC, 0x6E, 0xAD, 0x5F, 0x00, 0x00, // cmp [r14+rbp*2+5FADh], r13b
		0x75, 0x6F,                                     // jne slot used twice
		0x66, 0x90 });
	serverSet.Offset(0x433).Patch({
		0x6A, 0x02, 0x5A,                                     // push 2; pop rdx
		0x96,                                                 // xchg eax, esi
		0xD0, 0xCC,                                           // ror ah, 1
		0xC1, 0xE7, 0x08,                                     // shl edi, 8
		0x09, 0xF8,                                           // or  eax, edi
		0x66, 0x41, 0x89, 0x84, 0x6E, 0xAC, 0x5F, 0x00, 0x00, // mov [r14+rbp*2+5FACh], ax
		0x48, 0x8B, 0xCB,                                     // mov rcx, rbx
		0x90 });
#endif // !CLIENT_DLL
}

#endif // INVENTORY_CAPACITY_SDK_H
