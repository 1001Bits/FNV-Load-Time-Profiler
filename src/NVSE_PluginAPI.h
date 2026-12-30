#pragma once

// Minimal NVSE / xNVSE Plugin API definitions
// Extracted from xNVSE source for standalone compilation.
// For production, replace with the real xNVSE headers (set NVSE_DIR in CMake).

#include <cstdint>

typedef std::uint8_t  UInt8;
typedef std::uint16_t UInt16;
typedef std::uint32_t UInt32;

typedef UInt32 PluginHandle;

enum
{
	kPluginHandle_Invalid = 0xFFFFFFFF
};

enum
{
	kInterface_Serialization = 0,
	kInterface_Console,
	kInterface_Messaging,		// = 2
	kInterface_CommandTable,
	kInterface_StringVar,
	kInterface_ArrayVar,
	kInterface_Script,
	kInterface_Data,
	kInterface_EventManager,
	kInterface_Logging,
	kInterface_PlayerControls,
	kInterface_Max
};

// Main NVSE interface passed to NVSEPlugin_Query and NVSEPlugin_Load.
// Struct layout must match the real NVSEInterface (pointer offsets matter).
struct NVSEInterface
{
	UInt32	nvseVersion;
	UInt32	runtimeVersion;
	UInt32	editorVersion;
	UInt32	isEditor;

	bool	(* RegisterCommand)(void* info);		// CommandInfo*
	void	(* SetOpcodeBase)(UInt32 opcode);
	void *	(* QueryInterface)(UInt32 id);
	UInt32	(* GetPluginHandle)(void);

	// xNVSE 6.x+ additions
	bool	(* RegisterTypedCommand)(void* info, UInt32 retnType);
	const char *	(* GetRuntimeDirectory)(void);
};

struct PluginInfo
{
	enum
	{
		kInfoVersion = 1
	};

	UInt32			infoVersion;
	const char *	name;
	UInt32			version;
};

struct NVSEMessagingInterface
{
	struct Message
	{
		const char *	sender;
		UInt32			type;
		UInt32			dataLen;
		void *			data;
	};

	typedef void (* EventCallback)(Message * msg);

	enum
	{
		kMessage_PostLoad,				// 0  - after all plugins loaded
		kMessage_ExitGame,				// 1
		kMessage_ExitToMainMenu,		// 2
		kMessage_LoadGame,				// 3
		kMessage_SaveGame,				// 4
		kMessage_Precompile,			// 5  (deprecated)
		kMessage_PreLoadGame,			// 6
		kMessage_ExitGame_Console,		// 7
		kMessage_PostLoadGame,			// 8
		kMessage_PostPostLoad,			// 9  - after PostLoad dispatched to all
		kMessage_RuntimeScriptError,	// 10
		kMessage_DeleteGame,			// 11
		kMessage_RenameGame,			// 12
		kMessage_RenameNewGame,			// 13
		kMessage_NewGame,				// 14
		kMessage_DeleteGameName,		// 15
		kMessage_RenameGameName,		// 16
		kMessage_RenameNewGameName,		// 17
		kMessage_DeferredInit,			// 18 (xNVSE 6.0.6+, after main menu ready)
		kMessage_ClearScriptDataCache,	// 19
		kMessage_MainGameLoop,			// 20
		kMessage_Count
	};

	UInt32	interfaceVersion;
	bool	(* RegisterListener)(PluginHandle listener, const char * sender, EventCallback handler);
	bool	(* Dispatch)(PluginHandle sender, UInt32 messageType, void * data, UInt32 dataLen, const char * receiver);
};

// NVSE version macros
// Format: ((major & 0xFF) << 24) | ((minor & 0xFF) << 16) | ((build & 0xFFF) << 4)
#define MAKE_NVSE_VERSION(major, minor, build) \
	((((major) & 0xFF) << 24) | (((minor) & 0xFF) << 16) | (((build) & 0xFFF) << 4))
