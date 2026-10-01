#include <overlay/clipboard_history.h>

#include <windows.h>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>

namespace {
HGLOBAL copy_bytes(const void* data, size_t size) {
    HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, size);
    assert(block);
    void* target = GlobalLock(block);
    assert(target);
    std::memcpy(target, data, size);
    GlobalUnlock(block);
    return block;
}

void set_text_and_html(HWND owner, const wchar_t* text, const char* html) {
    assert(OpenClipboard(owner));
    assert(EmptyClipboard());
    assert(SetClipboardData(CF_UNICODETEXT, copy_bytes(text, (wcslen(text) + 1) * sizeof(wchar_t))));
    const UINT html_format = RegisterClipboardFormatW(L"HTML Format");
    assert(html_format);
    assert(SetClipboardData(html_format, copy_bytes(html, strlen(html) + 1)));
    assert(CloseClipboard());
}
}

int main() {
    HWND owner = CreateWindowExW(0, L"STATIC", L"clipboard-test", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    assert(owner);
    const auto path = std::filesystem::temp_directory_path() /
        ("overlay-clipboard-test-" + std::to_string(GetCurrentProcessId()) + ".db");
    std::string error;
    overlay::ClipboardHistory history;
    history.set_path(path);
    assert(history.load(&error));
    history.set_owner(owner);

    // Never overwrite clipboard data owned by the interactive user.
    if (CountClipboardFormats() != 0) {
        history.set_path({});
        DestroyWindow(owner);
        std::cout << "clipboard occupied; integration test skipped\n";
        return 77;
    }

    set_text_and_html(owner, L"first copy", "<b>first copy</b>");
    history.changed();
    assert(history.tick(7));
    const auto items = history.list().at("items");
    assert(items.size() == 1);
    const int64_t id = std::stoll(items[0].at("id").get<std::string>());
    const auto captured = history.get(id);
    assert(captured.at("formatCount") == 2);
    assert(captured.at("textData") == "first copy");
    assert(captured.at("formats").size() == 2);

    assert(OpenClipboard(owner)); assert(EmptyClipboard()); assert(CloseClipboard());
    history.changed(); history.tick(7);
    assert(history.restore(id, &error));
    const DWORD restored_sequence = GetClipboardSequenceNumber();
    history.changed(); history.tick(7);
    assert(history.list().at("items").size() == 1);
    assert(history.restore(id, &error));
    assert(GetClipboardSequenceNumber() == restored_sequence);
    assert(OpenClipboard(owner));
    const auto* text = static_cast<const wchar_t*>(GlobalLock(GetClipboardData(CF_UNICODETEXT)));
    assert(text && wcscmp(text, L"first copy") == 0);
    GlobalUnlock(GetClipboardData(CF_UNICODETEXT));
    const UINT html_format = RegisterClipboardFormatW(L"HTML Format");
    const auto* html = static_cast<const char*>(GlobalLock(GetClipboardData(html_format)));
    assert(html && std::string(html) == "<b>first copy</b>");
    GlobalUnlock(GetClipboardData(html_format));
    assert(CloseClipboard());

    const wchar_t edited[] = L"edited copy";
    assert(history.put_format(id, CF_UNICODETEXT, "", "memory",
        overlay::ClipboardHistory::encode(edited, sizeof(edited)), &error));
    assert(history.restore(id, &error));
    assert(GetClipboardSequenceNumber() != restored_sequence);
    assert(history.get(id).at("textData") == "edited copy");
    assert(history.remove(id, &error));
    assert(history.list().at("items").empty());

    assert(OpenClipboard(owner)); assert(EmptyClipboard()); assert(CloseClipboard());
    DestroyWindow(owner);
    history.set_path({});
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + "-wal");
    std::filesystem::remove(path.string() + "-shm");
}
