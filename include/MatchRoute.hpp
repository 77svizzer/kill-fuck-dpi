#pragma once
#include <windows.h>
#include <string>

namespace kfdpi {
bool ParseMatchHost(const std::wstring& text, std::wstring& host, unsigned* port = nullptr);
std::string MatchFilter(const std::wstring& endpoint);
void ShowMatchRoute(HWND owner, void (*click)(bool));
bool ReleaseMatchRoute(HWND owner);
bool HasMatchRoute();
}
