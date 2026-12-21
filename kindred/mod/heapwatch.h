// Heap watch (test 20): looks for the stray "bit 16" write that corrupted map objects in five crashes (tests 13-19).
#pragma once

namespace kindred::heapwatch {

bool Install();  // builds the vtable index from the exe's RTTI and adds the watchpoint handler
void Tick(bool hosting);  // game thread, every frame; scans only once this game has hosted a session

}  // namespace kindred::heapwatch
