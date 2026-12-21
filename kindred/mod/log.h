#pragma once
#include <string>

namespace kindred::log {

void Init(const std::wstring& path);  // truncates the log each launch
void Write(const char* level, const char* fmt, ...);
std::string Utf8(const std::wstring& w);

}  // namespace kindred::log

#define KLOG_INFO(...) ::kindred::log::Write("INFO ", __VA_ARGS__)
#define KLOG_ERROR(...) ::kindred::log::Write("ERROR", __VA_ARGS__)
