// Heap watch (test 20): looks for the stray "bit 16" write that corrupted map objects in five crashes (tests 13-19).
#pragma once

namespace kindred::heapwatch {

bool Install();  // builds the vtable index from the exe's RTTI, adds the update-list guard and the fix for the stray write;
                 // false if a guard or the fix isn't there
void Tick(bool hosting);  // game thread, every frame; scans only once this game has hosted a session

}  // namespace kindred::heapwatch
