#pragma once

// Runtime trampoline pool for callback wrapping (x86 version).
// Replaces compile-time template wrapper table with dynamically generated
// trampoline stubs, allowing up to 4096 callback slots.
//
// NVSE callback signature: void __cdecl callback(Message* msg)
// Dispatcher signature:    void __cdecl TrampolineTarget(uint32_t index, Message* msg)
//
// Each 32-byte slot contains a thunk that:
//   1. Re-pushes the Message* argument from the caller's frame
//   2. Pushes the slot index
//   3. Calls the shared TrampolineTarget function
//   4. Cleans up and returns

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdint>
#include <cstring>

#include "NVSE_PluginAPI.h"

class TrampolinePool
{
public:
	static constexpr size_t MAX_SLOTS = 4096;
	static constexpr size_t SLOT_SIZE = 32;  // bytes per trampoline stub

	using EventCallback = NVSEMessagingInterface::EventCallback;

	static TrampolinePool& Get()
	{
		static TrampolinePool instance;
		return instance;
	}

	// Initialize the pool. Must be called once before use.
	// targetFunc: shared dispatcher void __cdecl TrampolineTarget(uint32_t index, Message* msg)
	bool Initialize(void* targetFunc)
	{
		if (m_pool) return true; // already initialized

		m_targetFunc = (uintptr_t)targetFunc;

		// Allocate executable memory for all slots
		size_t totalSize = MAX_SLOTS * SLOT_SIZE;
		m_pool = (uint8_t*)VirtualAlloc(
			NULL, totalSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
		if (!m_pool) return false;

		// Pre-generate all trampoline stubs
		for (size_t i = 0; i < MAX_SLOTS; i++) {
			BuildStub(i);
		}

		FlushInstructionCache(GetCurrentProcess(), m_pool, totalSize);
		return true;
	}

	// Get the trampoline function pointer for a given slot index.
	// This pointer has the signature: void __cdecl (Message* msg)
	// It will call TrampolineTarget(index, msg).
	EventCallback GetTrampoline(size_t index) const
	{
		if (!m_pool || index >= MAX_SLOTS) return nullptr;
		return (EventCallback)(void*)(m_pool + index * SLOT_SIZE);
	}

	~TrampolinePool()
	{
		if (m_pool) {
			VirtualFree(m_pool, 0, MEM_RELEASE);
			m_pool = nullptr;
		}
	}

private:
	TrampolinePool() = default;

	// Build one x86 trampoline stub at slot `index`.
	//
	// On entry (called by NVSE dispatcher via __cdecl):
	//   [esp]   = return_address
	//   [esp+4] = Message*
	//
	// Layout (20 bytes used, 12 padding):
	//   [0..3]   push dword [esp+4]          ; FF 74 24 04  (re-push Message* arg)
	//   [4..8]   push <index>                ; 68 xx xx xx xx
	//   [9..13]  mov eax, <TrampolineTarget> ; B8 xx xx xx xx
	//   [14..15] call eax                    ; FF D0
	//   [16..18] add esp, 8                  ; 83 C4 08  (clean up our two pushes)
	//   [19]     ret                         ; C3
	//   [20..31] padding (CC)
	void BuildStub(size_t index)
	{
		uint8_t* stub = m_pool + index * SLOT_SIZE;

		// push dword [esp+4] — re-push the Message* argument
		stub[0] = 0xFF;
		stub[1] = 0x74;
		stub[2] = 0x24;
		stub[3] = 0x04;

		// push <index>
		stub[4] = 0x68;
		uint32_t idx32 = (uint32_t)index;
		memcpy(stub + 5, &idx32, 4);

		// mov eax, <TrampolineTarget>
		stub[9] = 0xB8;
		uint32_t target32 = (uint32_t)m_targetFunc;
		memcpy(stub + 10, &target32, 4);

		// call eax
		stub[14] = 0xFF;
		stub[15] = 0xD0;

		// add esp, 8
		stub[16] = 0x83;
		stub[17] = 0xC4;
		stub[18] = 0x08;

		// ret
		stub[19] = 0xC3;

		// Padding with INT3 for safety
		for (size_t j = 20; j < SLOT_SIZE; j++) {
			stub[j] = 0xCC;
		}
	}

	uint8_t*	m_pool = nullptr;
	uintptr_t	m_targetFunc = 0;
};
