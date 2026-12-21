// Crash report: if the process dies anyway (outside every guard), write a minidump + one log line.
//
// Kindred is one link in the unhandled-exception-filter chain: its filter writes the report, then returns
// whatever the previous filter returns (or EXCEPTION_CONTINUE_SEARCH), so the game's / Steam's own handling is
// unchanged. A filter installed later by someone else is never replaced: Relink() only puts Kindred back in
// front of it once, and then calls it after writing the report.
#pragma once
#include <string>

namespace kindred::crash {

// Installs the filter; dumps go to `dir`\crash-YYYYMMDD-HHMMSS.dmp. Idempotent.
bool Install(const std::wstring& dir);

// Called once from the game thread after the game has started: if the game (or Steam) installed its own
// unhandled-exception filter meanwhile, Kindred chains in front of it (and still calls it). Logged.
void Relink();

// Process detach: restores the previous filter, but only if Kindred's is still the current one.
void Uninstall();

// Tests: writes a dump for the current thread without crashing. True if the file was written.
bool WriteDumpForTest(const std::wstring& path);

}  // namespace kindred::crash
