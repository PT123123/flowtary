// slint_text_probe — 不经键盘、直接把一段输入文本投进 Flowtary 的 Slint 桥请求环。
// 仅用于自动化冒烟：验证「Render 之外的搜索管线」是否真的按 d/f 路由出结果。
// 前提：flowtary.exe 已启动（桥文件已映射）。
//   slint_text_probe "d flowtary"
#include <windows.h>

#include <cstdio>
#include <string>

#include "slint_bridge.h"

int wmain(int argc, wchar_t** argv) {
    bool wake = false;
    int argi = 1;
    if (argc > 2 && wcscmp(argv[1], L"--wake") == 0) { wake = true; argi = 2; }
    if (argi >= argc) {
        std::printf("usage: slint_text_probe [--wake] \"d flowtary\"\n");
        return 1;
    }
    if (wake) {
        // 先按一次 Alt+Space 把启动器叫到前台；本进程没有 GUI 窗口，不会抢回焦点。
        keybd_event(VK_MENU, 0, 0, 0);
        Sleep(60);
        keybd_event(VK_SPACE, 0, 0, 0);
        Sleep(60);
        keybd_event(VK_SPACE, 0, KEYEVENTF_KEYUP, 0);
        keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
        Sleep(1500);
    }
    const std::wstring path = slintbridge::BridgeFilePath();
    if (path.empty()) { std::printf("no bridge path\n"); return 1; }
    for (int i = 0; i < 50; ++i) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) break;
        Sleep(100);
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { std::printf("open bridge failed (%lu)\n", GetLastError()); return 1; }
    HANDLE map = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, (DWORD)sizeof(slintbridge::Bridge), nullptr);
    if (!map) { std::printf("map bridge failed (%lu)\n", GetLastError()); CloseHandle(file); return 1; }
    auto* b = (slintbridge::Bridge*)MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(slintbridge::Bridge));
    if (!b) { std::printf("view bridge failed (%lu)\n", GetLastError()); CloseHandle(map); CloseHandle(file); return 1; }

    HWND brain = FindWindowW(L"FlowtaryLauncher", nullptr);
    if (!brain) { std::printf("FlowtaryLauncher window not found\n"); return 1; }

    // wchar_t -> UTF-8
    std::string text;
    {
        const int n = WideCharToMultiByte(CP_UTF8, 0, argv[argi], -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            text.resize((size_t)n - 1);
            WideCharToMultiByte(CP_UTF8, 0, argv[argi], -1, text.data(), n, nullptr, nullptr);
        }
    }
    if (text.size() > (size_t)slintbridge::kTextMax) text.resize(slintbridge::kTextMax);

    const LONG head = InterlockedCompareExchange(&b->reqHead, 0, 0);
    const LONG tail = InterlockedCompareExchange(&b->reqTail, 0, 0);
    if (head - tail >= slintbridge::kReqRingSize) {
        std::printf("request ring full\n");
    } else {
        slintbridge::Req& r = b->req[head % slintbridge::kReqRingSize];
        r.op = slintbridge::kReqText;
        r.arg = 0;
        r.seq = (unsigned)head;
        r.textLen = (unsigned)text.size();
        memcpy(r.text, text.data(), text.size());
        InterlockedExchange(&b->reqHead, head + 1);   // 写完负载再发布
        PostMessageW(brain, slintbridge::kKickToBrain, 0, 0);
        std::printf("queued %zu bytes: %s\n", text.size(), text.c_str());
        Sleep(300);
    }
    UnmapViewOfFile(b);
    CloseHandle(map);
    CloseHandle(file);
    return 0;
}
