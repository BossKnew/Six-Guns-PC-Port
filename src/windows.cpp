#include "host.hpp"
#include <windows.h>
#include <string_view>

int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR args,int) {
    const std::wstring_view option=args?args:L"";
    return sg::desktop(option==L"--verify-files",option==L"--1080p"?1080:option==L"--1440p"?1440:0);
}
