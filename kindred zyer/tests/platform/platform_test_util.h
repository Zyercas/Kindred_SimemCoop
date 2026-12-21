// Helpers shared by the platform tests.
#pragma once
#include <windows.h>

#include <cstdint>
#include <string>

namespace ktp {

// %TEMP%\kindred_platform_tests (created).
std::wstring ScratchDir();

// Child-process modes (see test_platform.cpp). Returns the exit code if the mode doesn't crash.
int RunChild(const char* mode, const char* dir);

// Starts this exe with "--child <mode> <dir>", waits up to `timeoutMs`, returns the exit code (or ~0u on error).
DWORD RunSelfChild(const char* mode, const std::wstring& dir, DWORD timeoutMs = 60000);

std::string ReadFileUtf8(const std::wstring& path);

}  // namespace ktp
