// Addresses in DarkSoulsII.exe 1.03 (see docs/re-map.md). Only that build is supported.
#pragma once
#include <cstdint>

namespace kindred::game {

constexpr uint32_t kBuildTimestamp = 0x6322EF1D;  // PE timestamp of DarkSoulsII.exe 1.03

constexpr uintptr_t kNetHolder = 0x1616CF8;          // global; holder->[0] is the NetSessionManager
constexpr uintptr_t kCreateHostSession = 0x51F340;   // bool(NetSessionManager*, 0): create the host's session
constexpr uintptr_t kVtLobbyCreated = 0x11B0F70;     // CCallResult<SteamSessionLight, LobbyCreated_t> vtable
constexpr uintptr_t kVtLobbyEnter = 0x11B0F90;       // CCallResult<SteamSessionLight, LobbyEnter_t> vtable
constexpr uintptr_t kVtSteamSessionLight = 0x11B1058; // the session object; method 4 = get session key
constexpr uintptr_t kSearchResultCtor = 0xA3EFC0;    // session key (NRSessionSearchResult) constructor
constexpr uintptr_t kSearchResultDtor = 0xA3F0B0;
constexpr uintptr_t kSerializeKey = 0xA3FC20;        // bool(session info, stream)
constexpr uintptr_t kReadSessionInfo = 0x2511B0;     // bool(session info, {begin, end}, offset)
constexpr uintptr_t kStreamCtor = 0x84AE30;          // DLMemoryOutputStream(stream, buffer, size)
constexpr uintptr_t kStreamWrite = 0x84AF50;         // size_t(stream, src, n)
constexpr uintptr_t kGuestValues = 0x2AAA60;         // builds the guest's seven values (out, sign type, flag, flag)
constexpr uintptr_t kGuestFactory = 0x2C6330;        // creates the guest controller (mgr, session info, values, extra)
constexpr uintptr_t kHostFactory = 0x2C5F30;         // creates the host controller (mgr, guest ID, summon, position)
// The host controller's constructor (exe+0x2BC3F0) asks these two before it accepts a guest. Both only read.
constexpr uintptr_t kNoPenalty = 0x291C30;           // bool([[holder +0x30] +0x68], type*, 0, 0): no multiplayer penalty, no timed block on this area
constexpr uintptr_t kMayAccept = 0x2C6460;           // bool(mgr, {0, type, 1}): area, scripts and state allow a guest now
constexpr uintptr_t kSlotFree = 0x2C0700;            // bool(mgr +0x18, sign type): room for one more of this type. Reads
                                                     // only; the host controller's constructor asks the same question
// How many guests of our sign type (role mask 4) each area mode allows: {uint32 max, uint32 role mask} in .data.
// Default and mode 14, mode 13 (two rules), mode 8 (one boss), mode 3. Modes 2 and 12 have no such rule: no guests there.
constexpr uintptr_t kSlotRules[] = {0x157C750, 0x157C720, 0x157C790, 0x157C6E8, 0x157C698};
constexpr uintptr_t kLeaveSession = 0x5205D0;        // void(NetSessionManager*): ends the current session
constexpr uintptr_t kJoinWithKey = 0x520450;         // bool(NetSessionManager*, session info): start joining
constexpr uintptr_t kGuestEndRequest = 0x2C2820;     // NetSummonJoinMultiplayCtrl method 6 (ctrl, reason)
constexpr uintptr_t kGuestEvent = 0x2C2A80;          // NetSummonJoinMultiplayCtrl method 5 (ctrl, data): state 2 -> 3
constexpr uintptr_t kVtCbLobbyChatUpdate = 0x11B0FD0; // CCallback<SteamSessionLight, LobbyChatUpdate_t>
constexpr uintptr_t kVtCbP2PRequest = 0x11B0FF0;      // CCallback<SteamSessionLight, P2PSessionRequest_t>
constexpr uintptr_t kVtCbP2PFail = 0x11B1010;         // CCallback<SteamSessionLight, P2PSessionConnectFail_t>
constexpr uintptr_t kVtJoinCtrl = 0x10D7BD8;         // NetSummonJoinMultiplayCtrl (guest)
constexpr uintptr_t kVtAcceptCtrl = 0x10D7998;       // NetSummonAcceptMultiplayCtrl (host)

// Area event conditions about multiplayer: evaluate methods (vtable slot 1), bool(condition*).
constexpr uintptr_t kEvIsMultiPlay = 0x46FE70;       // EventConditionNet_IsMultiPlay: want at +0x10
constexpr uintptr_t kEvIsHost = 0x46FDC0;            // EventConditionNet_IsHost: want +0x10, mode +0x11
constexpr uintptr_t kEvIsHostDead = 0x46FE10;        // EventConditionNet_IsHostDead: want +0x10
constexpr uintptr_t kEvIsOffline = 0x46FF20;         // EventConditionNet_IsOffline: want +0x10
constexpr uintptr_t kEvInsideZone = 0x46FB80;        // EventConditionMap_IsPlayerInsideMultiPlayZone: zone +0x10, want +0x14
constexpr uintptr_t kEvPlayerCount = 0x46FCB0;       // EventConditionNet_CompareMultiPlayNum: +0x10..+0x1C

// The game's own answers behind those checks, all bool(net object at GameManagerImp +0x22F0):
constexpr uintptr_t kNetIsMultiPlay = 0x513580;      // in a session: IsMultiPlay conditions and EzState function 130603
constexpr uintptr_t kNetIsClient = 0x513440;         // a visitor in a session: EzState function 130602 ("am I a guest")
constexpr uintptr_t kIsVisitor = 0x5135F0;           // GameManagerImp method 11 (bit 6 of +0x24B1): this game is in
                                                     // another player's world; checked from ~80 places
// Return addresses of the calls Kindred answers differently for the guest in a Kindred session:
constexpr uintptr_t kRetScriptIsClient = 0x45DD67;   // EzState env dispatcher (exe+0x45C6A0), function 130602: event
                                                     // and talk scripts end themselves for guests (levers, doors, NPC talk)
constexpr uintptr_t kInSession = 0x25F690;           // bool(session object = net +0x3B8): session state is 1 or 2
constexpr uintptr_t kRetBonfireUse = 0x1CB9D9;       // bonfire "use" check (exe+0x1CB950): in a session nobody can rest
                                                     // ("Cannot use bonfire", mapevent.fmg 1107); then exe+0x17DC40 starts it
constexpr uintptr_t kRetBonfireRest = 0x199C2E;      // bonfire menu state machine (exe+0x199A70, EventManager +0x50)
                                                     // state 10: in a session it calls exe+0x1994E0, which closes the menu
constexpr uintptr_t kSessionState = 0x25EA40;        // int(session object): [[+0x10]+0x68], not 0 during multiplayer (leaf)
constexpr uintptr_t kRetBonfireState2 = 0x17EE9B;    // bonfire manager update (exe+0x17ED90) state 2 (resting): if that is
                                                     // not 0 it closes the menu through exe+0x1994E0 as well
// The rest's world reset (bonfire manager entering "resting", its only caller, exe+0x17F062): enemy generators
// (GameManagerImp +0x40, exe+0x417210: enemies come back), map objects (exe+0x3C1B50) and area events (exe+0x44F880).
// On a visitor the generator part does nothing (the host owns the enemies), so a guest's rest respawns nothing.
constexpr uintptr_t kWorldReset = 0x17FD70;          // void()
// Boss fight in progress: [[GameManagerImp +0x70] +0x88] +0x14 > 0 (as EventConditionEvent_IsBossBattle reads it).
constexpr uintptr_t kRetBonfireGuide = 0x453DD6;     // key guide update (exe+0x453CE0): types 13/14, "Light bonfire" and
                                                     // "Rest at bonfire" (keyguide.fmg 109/110), hidden for visitors
// Enemy sync received from the other player (NetEnemyManager, exe+0x518920) looks up each enemy with
// bool(area sync object, index, out): area id at sync +0x18, area owner by id exe+0x3BCE40(GameManagerImp +0x38).
// For an index without bit 0x800 it reads the owner's enemy list +0x168 without a null check: null while that area is
// not loaded on this game. The guest's game crashed there (test 19) when the host's data named an area it hadn't loaded.
constexpr uintptr_t kNetEnemyLookup = 0x5177C0;
constexpr uintptr_t kAreaById = 0x3BCE40;            // MapAreaCtrlOwner* (map manager, area id)
// Entity update lists (GameManagerImp +0x78): void(manager, arg, first list, count). 32 circular doubly linked lists,
// sentinel at manager +0x08 + 16*i (node +0x00 prev, +0x08 next); the object is node - 0x20, Update = its vtable +0x30.
// Tests 19 and 21 crashed here after the host travelled: a node of an object from the area just unloaded was still
// listed, its memory already reused (vtable 0x7FF700000000 in test 21, next pointer garbage in test 19).
constexpr uintptr_t kUpdateLists = 0x40D2E0;
constexpr uintptr_t kUpdateListsParallel = 0x40D390; // the same lists on worker threads: list 9 every frame (exe+0x1BFD99).
                                                     // (manager, jobs, context, first list, count, max threads)
// Window messages: (input device, hwnd, msg, wparam, lparam), called by the window procedure exe+0x2EAC00, result unused.
// The device's mouse object at +0x60 is made later than the window; focus messages test it for null, mouse messages don't.
constexpr uintptr_t kInputMessage = 0xAF0380;
constexpr size_t kInputMouse = 0x60;
// Journeys (docs/re-map.md, 22 Dec 2026). A journey's request: type at +0x04, map at +0x08.
constexpr uintptr_t kBonfireTravel = 0xD5170;        // FeGroupTestBonfireTransitionList method 16 (list): confirm a row
constexpr uintptr_t kHomewardCastable = 0x1A48A0;    // bool(): cast condition 3, only the homeward miracle has it
constexpr uintptr_t kOfferNewGamePlus = 0xD81E0;     // bool(bonfire menu): show the New Game+ row
constexpr uintptr_t kNewGamePlusYes = 0xD8780;       // void(bonfire menu): "Yes" in the New Game+ question; the pair is
constexpr uintptr_t kNewGamePlusNo = 0xD81C0;        // void(bonfire menu): "No"   built in exe+0xD9A10
constexpr uintptr_t kWarp = 0x184830;                // (queue = [[GM +0x70] +0x70], request): bonfire, script, item journeys
constexpr uintptr_t kFreeEnemyRecords = 0x40DB30;    // (list): the only function that frees an area's enemy records
constexpr uintptr_t kEventUpdate = 0x4503E0;         // event manager (GM +0x70) update (manager, float* dt), once a frame;
                                                     // the game's own rest reset runs inside it (exe+0x17F062)
// Area owners: [[GM +0x38] +0x08], pointers at +0x38, int16 count at +0x1B6 (max 42). Owner: area id +0x08, load state
// byte +0x1E8, 5 = loaded (exe+0x3BCF30 tests exactly that). [GM +0x38] +0x200 is NOT the loaded areas: it is a cache
// of three area snapshots, never updated on a visitor's game.
constexpr size_t kAreaState = 0x1E8;
constexpr uint8_t kAreaLoaded = 5;

// Public RE for 1.03 (community tables; .pdata function starts checked against the exe, behaviour unverified in game).
constexpr uintptr_t kGameManager = 0x16148F0;        // global GameManagerImp*
constexpr uintptr_t kSendEveryoneHome = 0x2C9220;    // guest "everyone go home" (mgr, reason)
// (The "go home" dispatcher at exe+0x18FFCF is not hooked: the game also enters it at +3, inside a 5-byte patch;
// test 16 crashed twice there. See docs/re-map.md.)
constexpr uintptr_t kKeyGuideShow = 0x4554E0;        // key guide manager "show" (manager, info): the action prompts
constexpr uintptr_t kEventFlagSet = 0x4750B0;        // (flag manager, id, value)

bool IsSupportedBuild();
uintptr_t Addr(uintptr_t rva);

}  // namespace kindred::game
