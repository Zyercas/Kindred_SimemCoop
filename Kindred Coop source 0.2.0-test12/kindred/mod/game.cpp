#include "game.h"

#include <windows.h>

namespace kindred::game {

uintptr_t Addr(uintptr_t rva) { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + rva; }

bool IsSupportedBuild() {
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return nt->FileHeader.TimeDateStamp == kBuildTimestamp;
}

}  // namespace kindred::game
