#pragma once

// x86 inline function hooking utility.
// Patches the first 5+ bytes of a target function with a JMP rel32
// to a hook function, and creates a trampoline to call the original.
//
// x86: JMP rel32 = E9 xx xx xx xx (5 bytes minimum)
// Trampoline = stolen bytes + JMP back to original+patchSize

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdint>
#include <cstring>

class InlineHook
{
public:
	static constexpr size_t MIN_PATCH_SIZE = 5;		// JMP rel32
	static constexpr size_t TRAMP_SIZE = 64;		// generous trampoline buffer

	InlineHook() = default;
	~InlineHook() { Uninstall(); }

	// Install hook: redirect targetAddr to hookFunc.
	// stolenBytes: number of bytes to steal (must be >= 5, on instruction boundary)
	bool Install(uintptr_t targetAddr, void* hookFunc, size_t stolenBytes = MIN_PATCH_SIZE)
	{
		if (m_installed || !targetAddr || !hookFunc) return false;
		if (stolenBytes < MIN_PATCH_SIZE || stolenBytes > MAX_STOLEN) return false;

		m_target = targetAddr;
		m_patchSize = stolenBytes;

		// Allocate executable memory for trampoline
		m_trampoline = (uint8_t*)VirtualAlloc(
			NULL, TRAMP_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
		if (!m_trampoline) return false;

		// Save original bytes
		memcpy(m_savedBytes, (void*)m_target, m_patchSize);

		// Build trampoline: original bytes + JMP back to target+patchSize
		memcpy(m_trampoline, m_savedBytes, m_patchSize);
		WriteJump(m_trampoline + m_patchSize, m_target + m_patchSize);

		// Patch target with JMP to hook, NOP the rest
		DWORD oldProtect = 0;
		VirtualProtect((void*)m_target, m_patchSize, PAGE_EXECUTE_READWRITE, &oldProtect);
		WriteJump((uint8_t*)m_target, (uintptr_t)hookFunc);
		// NOP remaining bytes beyond the 5-byte jump
		for (size_t i = MIN_PATCH_SIZE; i < m_patchSize; i++) {
			((uint8_t*)m_target)[i] = 0x90;
		}
		VirtualProtect((void*)m_target, m_patchSize, oldProtect, &oldProtect);
		FlushInstructionCache(GetCurrentProcess(), (void*)m_target, m_patchSize);

		m_installed = true;
		return true;
	}

	void Uninstall()
	{
		if (!m_installed) return;

		// Restore original bytes
		DWORD oldProtect = 0;
		VirtualProtect((void*)m_target, m_patchSize, PAGE_EXECUTE_READWRITE, &oldProtect);
		memcpy((void*)m_target, m_savedBytes, m_patchSize);
		VirtualProtect((void*)m_target, m_patchSize, oldProtect, &oldProtect);
		FlushInstructionCache(GetCurrentProcess(), (void*)m_target, m_patchSize);

		if (m_trampoline) {
			VirtualFree(m_trampoline, 0, MEM_RELEASE);
			m_trampoline = nullptr;
		}

		m_installed = false;
	}

	template<typename T>
	T GetOriginal() const { return (T)(void*)m_trampoline; }

	bool IsInstalled() const { return m_installed; }

private:
	// Write "JMP rel32" (5 bytes, no register clobbering)
	static void WriteJump(uint8_t* dst, uintptr_t target)
	{
		dst[0] = 0xE9;	// JMP rel32
		uint32_t rel = (uint32_t)(target - (uintptr_t)dst - 5);
		memcpy(dst + 1, &rel, 4);
	}

	static constexpr size_t MAX_STOLEN = 32;

	uintptr_t	m_target = 0;
	uint8_t*	m_trampoline = nullptr;
	uint8_t		m_savedBytes[MAX_STOLEN] = {};
	size_t		m_patchSize = MIN_PATCH_SIZE;
	bool		m_installed = false;
};
