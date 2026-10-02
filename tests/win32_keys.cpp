#include <Windows.h>
#include <cstdlib>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3 || argc % 2 != 1) return 2;
    std::vector<INPUT> keys;
    for (int i = 1; i < argc; i += 2) {
        INPUT key{};
        key.type = INPUT_KEYBOARD;
        key.ki.wVk = static_cast<WORD>(std::atoi(argv[i]));
        key.ki.wScan = static_cast<WORD>(MapVirtualKeyW(key.ki.wVk, MAPVK_VK_TO_VSC));
        key.ki.dwFlags = std::atoi(argv[i + 1]) ? KEYEVENTF_KEYUP : 0;
        if (key.ki.wVk == VK_RMENU || key.ki.wVk == VK_RCONTROL) key.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        keys.push_back(key);
    }
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    if (SendInput(static_cast<UINT>(keys.size()), keys.data(), sizeof(INPUT)) != keys.size()) return 3;
    const auto deadline = GetTickCount64() + 100;
    do {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        Sleep(1);
    } while (GetTickCount64() < deadline);
}
