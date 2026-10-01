#include <overlay/clipboard_history.h>
#include <overlay/command_registry.h>

#include <windows.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <vector>

namespace overlay {
namespace {
using json = nlohmann::json;

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string utf8(const wchar_t* data, int length) {
    if (!data || length <= 0) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, data, length, nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    if (size) WideCharToMultiByte(CP_UTF8, 0, data, length, result.data(), size, nullptr, nullptr);
    return result;
}

std::string format_name(UINT format) {
    wchar_t buffer[256]{};
    const int size = GetClipboardFormatNameW(format, buffer, 256);
    return size ? utf8(buffer, size) : std::string{};
}

struct FormatData { UINT format; std::string name; std::string kind; std::string data; };

bool bitmap_data(HBITMAP bitmap, std::string& bytes) {
    BITMAP info{};
    if (!GetObjectW(bitmap, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0) return false;
    const uint64_t pixel_size = static_cast<uint64_t>(info.bmWidth) * info.bmHeight * 4;
    if (pixel_size > std::numeric_limits<int>::max()) return false;
    BITMAPINFO header{};
    header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    header.bmiHeader.biWidth = info.bmWidth;
    header.bmiHeader.biHeight = info.bmHeight;
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = 32;
    header.bmiHeader.biCompression = BI_RGB;
    header.bmiHeader.biSizeImage = static_cast<DWORD>(pixel_size);
    bytes.resize(sizeof(BITMAPINFOHEADER) + static_cast<size_t>(pixel_size));
    std::memcpy(bytes.data(), &header.bmiHeader, sizeof(BITMAPINFOHEADER));
    HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, bitmap, 0, info.bmHeight,
        bytes.data() + sizeof(BITMAPINFOHEADER), &header, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    return lines == info.bmHeight;
}

bool read_format(UINT format, FormatData& output) {
    HANDLE handle = GetClipboardData(format);
    if (!handle) return false;
    output = {format, format_name(format), "memory", {}};
    if (format == CF_BITMAP) {
        output.kind = "bitmap";
        return bitmap_data(static_cast<HBITMAP>(handle), output.data);
    }
    if (format == CF_ENHMETAFILE) {
        output.kind = "enhmetafile";
        const UINT size = GetEnhMetaFileBits(static_cast<HENHMETAFILE>(handle), 0, nullptr);
        if (!size) return false;
        output.data.resize(size);
        return GetEnhMetaFileBits(static_cast<HENHMETAFILE>(handle), size,
            reinterpret_cast<BYTE*>(output.data.data())) == size;
    }
    if (format == CF_METAFILEPICT) {
        output.kind = "metafile";
        auto* picture = static_cast<METAFILEPICT*>(GlobalLock(handle));
        if (!picture) return false;
        const UINT size = GetMetaFileBitsEx(picture->hMF, 0, nullptr);
        if (size) {
            output.data.resize(sizeof(LONG) * 3 + size);
            LONG header[] = {picture->mm, picture->xExt, picture->yExt};
            std::memcpy(output.data.data(), header, sizeof(header));
            GetMetaFileBitsEx(picture->hMF, size, output.data.data() + sizeof(header));
        }
        GlobalUnlock(handle);
        return size != 0;
    }
    if (format == CF_PALETTE) {
        output.kind = "palette";
        const UINT count = GetPaletteEntries(static_cast<HPALETTE>(handle), 0, 0, nullptr);
        if (!count || count > 65535) return false;
        output.data.resize(sizeof(WORD) * 2 + count * sizeof(PALETTEENTRY));
        WORD header[] = {0x300, static_cast<WORD>(count)};
        std::memcpy(output.data.data(), header, sizeof(header));
        return GetPaletteEntries(static_cast<HPALETTE>(handle), 0, count,
            reinterpret_cast<PALETTEENTRY*>(output.data.data() + sizeof(header))) == count;
    }
    if (format == CF_OWNERDISPLAY || (format >= CF_GDIOBJFIRST && format <= CF_GDIOBJLAST) ||
        (format >= CF_DSPTEXT && format <= CF_DSPENHMETAFILE)) return false;
    const SIZE_T size = GlobalSize(handle);
    if (!size || size > static_cast<SIZE_T>(std::numeric_limits<int>::max())) return false;
    const void* data = GlobalLock(handle);
    if (!data) return false;
    output.data.assign(static_cast<const char*>(data), size);
    GlobalUnlock(handle);
    return true;
}

HGLOBAL global_copy(const std::string& bytes) {
    HGLOBAL result = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (!result) return nullptr;
    void* data = GlobalLock(result);
    if (!data) { GlobalFree(result); return nullptr; }
    std::memcpy(data, bytes.data(), bytes.size());
    GlobalUnlock(result);
    return result;
}

HANDLE restore_handle(const FormatData& value) {
    if (value.kind == "memory") return global_copy(value.data);
    if (value.kind == "enhmetafile") return SetEnhMetaFileBits(static_cast<UINT>(value.data.size()),
        reinterpret_cast<const BYTE*>(value.data.data()));
    if (value.kind == "bitmap") {
        if (value.data.size() < sizeof(BITMAPINFOHEADER)) return nullptr;
        const auto* header = reinterpret_cast<const BITMAPINFO*>(value.data.data());
        const auto offset = header->bmiHeader.biSize;
        if (offset < sizeof(BITMAPINFOHEADER) || offset > value.data.size()) return nullptr;
        HDC dc = GetDC(nullptr);
        HBITMAP result = CreateDIBitmap(dc, &header->bmiHeader, CBM_INIT,
            value.data.data() + offset, header, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        return result;
    }
    if (value.kind == "metafile") {
        if (value.data.size() <= sizeof(LONG) * 3) return nullptr;
        LONG header[3];
        std::memcpy(header, value.data.data(), sizeof(header));
        HMETAFILE metafile = SetMetaFileBitsEx(static_cast<UINT>(value.data.size() - sizeof(header)),
            reinterpret_cast<const BYTE*>(value.data.data() + sizeof(header)));
        if (!metafile) return nullptr;
        HGLOBAL result = GlobalAlloc(GMEM_MOVEABLE, sizeof(METAFILEPICT));
        if (!result) { DeleteMetaFile(metafile); return nullptr; }
        auto* picture = static_cast<METAFILEPICT*>(GlobalLock(result));
        *picture = {header[0], header[1], header[2], metafile};
        GlobalUnlock(result);
        return result;
    }
    if (value.kind == "palette") {
        if (value.data.size() < sizeof(WORD) * 2) return nullptr;
        const auto* palette = reinterpret_cast<const LOGPALETTE*>(value.data.data());
        if (value.data.size() != sizeof(WORD) * 2 + palette->palNumEntries * sizeof(PALETTEENTRY)) return nullptr;
        return CreatePalette(palette);
    }
    return nullptr;
}

void free_handle(const FormatData& value, HANDLE handle) {
    if (!handle) return;
    if (value.kind == "bitmap") DeleteObject(handle);
    else if (value.kind == "enhmetafile") DeleteEnhMetaFile(static_cast<HENHMETAFILE>(handle));
    else if (value.kind == "palette") DeleteObject(handle);
    else if (value.kind == "metafile") {
        auto* picture = static_cast<METAFILEPICT*>(GlobalLock(handle));
        if (picture) { DeleteMetaFile(picture->hMF); GlobalUnlock(handle); }
        GlobalFree(handle);
    } else GlobalFree(handle);
}

std::string text_preview(const std::vector<FormatData>& formats) {
    for (const auto& format : formats) {
        if (format.format != CF_UNICODETEXT || format.data.size() < sizeof(wchar_t)) continue;
        const auto* wide = reinterpret_cast<const wchar_t*>(format.data.data());
        const size_t length = std::min<size_t>(format.data.size() / sizeof(wchar_t), 2000);
        size_t end = 0;
        while (end < length && wide[end]) ++end;
        return utf8(wide, static_cast<int>(end));
    }
    return {};
}

json item_json(sqlite3_stmt* stmt) {
    const auto* text = sqlite3_column_text(stmt, 2);
    const auto* display = sqlite3_column_text(stmt, 3);
    return {{"id", std::to_string(sqlite3_column_int64(stmt, 0))},
        {"timeCopied", sqlite3_column_int64(stmt, 1)},
        {"textData", text && *text ? reinterpret_cast<const char*>(text) :
            (display && std::strcmp(reinterpret_cast<const char*>(display), "png") == 0 ? "[Image]" : "[Clipboard item]")},
        {"displayFormat", display ? reinterpret_cast<const char*>(display) : "text"},
        {"formatCount", sqlite3_column_int(stmt, 4)}};
}

} // namespace

void ClipboardHistory::set_path(std::filesystem::path path) {
    std::lock_guard lock(mutex_);
    db_.close(); path_ = std::move(path);
}

bool ClipboardHistory::load(std::string* error) {
    std::lock_guard lock(mutex_);
    if (!db_.open(path_, error)) return false;
    return db_.exec("CREATE TABLE IF NOT EXISTS clipboard_items (id INTEGER PRIMARY KEY, copied_at INTEGER NOT NULL, preview TEXT NOT NULL, display_format TEXT NOT NULL);"
        "CREATE INDEX IF NOT EXISTS clipboard_items_time ON clipboard_items(copied_at DESC,id DESC);"
        "CREATE TABLE IF NOT EXISTS clipboard_formats (item_id INTEGER NOT NULL REFERENCES clipboard_items(id) ON DELETE CASCADE, format INTEGER NOT NULL, name TEXT NOT NULL, kind TEXT NOT NULL, data BLOB NOT NULL, PRIMARY KEY(item_id,format));", error);
}

void ClipboardHistory::set_owner(void* window) {
    std::lock_guard lock(mutex_);
    owner_ = window;
}

void ClipboardHistory::changed() {
    std::lock_guard lock(mutex_);
    const UINT sequence = GetClipboardSequenceNumber();
    if (sequence != own_sequence_) { pending_sequence_ = sequence; last_restored_id_ = 0; next_retry_ms_ = 0; }
}

bool ClipboardHistory::tick(uint32_t retention_days) {
    const int64_t now = now_ms();
    bool captured = false;
    bool pending = false;
    {
        std::lock_guard lock(mutex_);
        pending = pending_sequence_ && now >= next_retry_ms_;
    }
    if (pending) {
        std::string error;
        captured = capture(&error);
        if (!captured && !error.empty()) OutputDebugStringA(("clipboard capture: " + error + "\n").c_str());
    }
    if (now >= next_prune_ms_) {
        std::string error;
        if (!prune(retention_days, &error)) OutputDebugStringA(("clipboard prune: " + error + "\n").c_str());
        next_prune_ms_ = now + 60 * 60 * 1000;
    }
    return captured;
}

bool ClipboardHistory::capture(std::string* error) {
    std::lock_guard lock(mutex_);
    if (!pending_sequence_ || pending_sequence_ == own_sequence_) { pending_sequence_ = 0; return true; }
    if (!OpenClipboard(static_cast<HWND>(owner_))) { next_retry_ms_ = now_ms() + 100; return false; }
    const UINT sequence = GetClipboardSequenceNumber();
    std::vector<FormatData> formats;
    UINT format = 0;
    while ((format = EnumClipboardFormats(format)) != 0) {
        FormatData data;
        if (read_format(format, data)) formats.push_back(std::move(data));
    }
    CloseClipboard();
    pending_sequence_ = 0;
    if (formats.empty() || sequence == own_sequence_) return true;
    const auto preview = text_preview(formats);
    const auto display = std::any_of(formats.begin(), formats.end(), [](const auto& f) {
        return f.format == CF_DIB || f.format == CF_DIBV5 || f.format == CF_BITMAP || f.name == "PNG";
    }) ? "png" : preview.empty() ? "file" : "text";
    if (!db_.exec("BEGIN IMMEDIATE", error)) return false;
    SqliteStatement item(db_.get(), "INSERT INTO clipboard_items(copied_at,preview,display_format) VALUES(?,?,?)");
    bool ok = item.valid();
    if (ok) {
        sqlite3_bind_int64(item.get(), 1, now_ms());
        sqlite3_bind_text(item.get(), 2, preview.c_str(), static_cast<int>(preview.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(item.get(), 3, display, -1, SQLITE_STATIC);
        ok = sqlite3_step(item.get()) == SQLITE_DONE;
    }
    const sqlite3_int64 id = sqlite3_last_insert_rowid(db_.get());
    SqliteStatement write(db_.get(), "INSERT INTO clipboard_formats(item_id,format,name,kind,data) VALUES(?,?,?,?,?)");
    ok = ok && write.valid();
    for (const auto& value : formats) {
        if (!ok) break;
        sqlite3_reset(write.get()); sqlite3_clear_bindings(write.get());
        sqlite3_bind_int64(write.get(), 1, id);
        sqlite3_bind_int(write.get(), 2, value.format);
        sqlite3_bind_text(write.get(), 3, value.name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(write.get(), 4, value.kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_blob64(write.get(), 5, value.data.data(), value.data.size(), SQLITE_TRANSIENT);
        ok = sqlite3_step(write.get()) == SQLITE_DONE;
    }
    if (!ok) {
        if (error) *error = db_.error();
        db_.exec("ROLLBACK");
        pending_sequence_ = sequence;
        next_retry_ms_ = now_ms() + 500;
        return false;
    }
    if (db_.exec("COMMIT", error)) return true;
    db_.exec("ROLLBACK");
    pending_sequence_ = sequence;
    next_retry_ms_ = now_ms() + 500;
    return false;
}

json ClipboardHistory::list(uint32_t limit) const {
    std::lock_guard lock(mutex_);
    json items = json::array();
    SqliteStatement stmt(db_.get(), "SELECT i.id,i.copied_at,i.preview,i.display_format,COUNT(f.format) FROM clipboard_items i JOIN clipboard_formats f ON f.item_id=i.id GROUP BY i.id ORDER BY i.copied_at DESC,i.id DESC LIMIT ?");
    if (stmt.valid()) {
        sqlite3_bind_int(stmt.get(), 1, static_cast<int>(std::min(limit, 500u)));
        while (sqlite3_step(stmt.get()) == SQLITE_ROW) items.push_back(item_json(stmt.get()));
    }
    return {{"status", items.empty() ? "empty" : "items"}, {"available", db_.get() != nullptr},
        {"canDelete", true}, {"items", std::move(items)}};
}

void ClipboardHistory::register_commands(CommandRegistry& commands) {
    commands.register_command({"overlay.clipboard.list", "List clipboard history", 0}, [this](const std::string& args) {
        const auto value = json::parse(args);
        return CommandResult{OVL_OK, list(value.value("limit", 100u)).dump(), {}};
    }, 0);
    commands.register_command({"overlay.clipboard.get", "Read all original formats in a clipboard item", 0}, [this](const std::string& args) {
        const auto value = json::parse(args);
        const auto item = get(value.at("id").get<int64_t>());
        return item.is_null() ? CommandResult{OVL_NOT_FOUND, {}, "clipboard item was not found"}
            : CommandResult{OVL_OK, item.dump(), {}};
    }, 0);
    commands.register_command({"overlay.clipboard.restore", "Restore a clipboard item to Windows", 0}, [this](const std::string& args) {
        const auto value = json::parse(args);
        std::string error;
        const bool ok = restore(value.at("id").get<int64_t>(), &error);
        return CommandResult{static_cast<uint32_t>(ok ? OVL_OK : OVL_NOT_FOUND), ok ? "true" : "", std::move(error)};
    }, 0);
    commands.register_command({"overlay.clipboard.delete", "Delete a clipboard item", 0}, [this](const std::string& args) {
        const auto value = json::parse(args);
        std::string error;
        const bool ok = remove(value.at("id").get<int64_t>(), &error);
        return CommandResult{static_cast<uint32_t>(ok ? OVL_OK : OVL_NOT_FOUND), ok ? "true" : "", std::move(error)};
    }, 0);
    commands.register_command({"overlay.clipboard.clear", "Clear clipboard history", 0}, [this](const std::string&) {
        std::string error;
        const bool ok = clear(&error);
        return CommandResult{static_cast<uint32_t>(ok ? OVL_OK : OVL_INTERNAL_ERROR), ok ? "true" : "", std::move(error)};
    }, 0);
    commands.register_command({"overlay.clipboard.format.put", "Add or replace a clipboard format using base64 data", 0}, [this](const std::string& args) {
        const auto value = json::parse(args);
        std::string error;
        const bool ok = put_format(value.at("id").get<int64_t>(), value.at("format").get<uint32_t>(),
            value.value("name", std::string{}), value.at("kind").get<std::string>(),
            value.at("data").get<std::string>(), &error);
        return CommandResult{static_cast<uint32_t>(ok ? OVL_OK : OVL_INVALID_ARGUMENT), ok ? "true" : "", std::move(error)};
    }, 0);
    commands.register_command({"overlay.clipboard.format.delete", "Remove one clipboard format", 0}, [this](const std::string& args) {
        const auto value = json::parse(args);
        std::string error;
        const bool ok = remove_format(value.at("id").get<int64_t>(), value.at("format").get<uint32_t>(), &error);
        return CommandResult{static_cast<uint32_t>(ok ? OVL_OK : OVL_INVALID_ARGUMENT), ok ? "true" : "", std::move(error)};
    }, 0);
}

json ClipboardHistory::get(int64_t id) const {
    std::lock_guard lock(mutex_);
    SqliteStatement item(db_.get(), "SELECT i.id,i.copied_at,i.preview,i.display_format,COUNT(f.format) FROM clipboard_items i JOIN clipboard_formats f ON f.item_id=i.id WHERE i.id=? GROUP BY i.id");
    if (!item.valid()) return nullptr;
    sqlite3_bind_int64(item.get(), 1, id);
    if (sqlite3_step(item.get()) != SQLITE_ROW) return nullptr;
    json result = item_json(item.get());
    result["formats"] = json::array();
    SqliteStatement formats(db_.get(), "SELECT format,name,kind,data FROM clipboard_formats WHERE item_id=? ORDER BY format");
    if (!formats.valid()) return result;
    sqlite3_bind_int64(formats.get(), 1, id);
    while (sqlite3_step(formats.get()) == SQLITE_ROW) {
        const void* data = sqlite3_column_blob(formats.get(), 3);
        const size_t size = sqlite3_column_bytes(formats.get(), 3);
        result["formats"].push_back({{"format", sqlite3_column_int(formats.get(), 0)},
            {"name", reinterpret_cast<const char*>(sqlite3_column_text(formats.get(), 1))},
            {"kind", reinterpret_cast<const char*>(sqlite3_column_text(formats.get(), 2))},
            {"data", encode(data, size)}});
    }
    return result;
}

bool ClipboardHistory::restore(int64_t id, std::string* error) {
    std::lock_guard lock(mutex_);
    if (id == last_restored_id_ && GetClipboardSequenceNumber() == own_sequence_) return true;
    SqliteStatement stmt(db_.get(), "SELECT format,name,kind,data FROM clipboard_formats WHERE item_id=? ORDER BY format");
    if (!stmt.valid()) { if (error) *error = db_.error(); return false; }
    sqlite3_bind_int64(stmt.get(), 1, id);
    std::vector<FormatData> formats;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        const auto* data = static_cast<const char*>(sqlite3_column_blob(stmt.get(), 3));
        formats.push_back({static_cast<UINT>(sqlite3_column_int(stmt.get(), 0)),
            reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 1)),
            reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 2)),
            std::string(data, sqlite3_column_bytes(stmt.get(), 3))});
    }
    if (formats.empty()) { if (error) *error = "clipboard item was not found"; return false; }
    std::vector<std::pair<UINT, HANDLE>> handles;
    for (const auto& format : formats) {
        UINT id_to_set = format.format;
        if (!format.name.empty()) {
            const int length = MultiByteToWideChar(CP_UTF8, 0, format.name.c_str(), -1, nullptr, 0);
            std::wstring name(length, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, format.name.c_str(), -1, name.data(), length);
            id_to_set = RegisterClipboardFormatW(name.c_str());
        }
        HANDLE handle = id_to_set ? restore_handle(format) : nullptr;
        if (!handle) {
            for (size_t i = 0; i < handles.size(); ++i) free_handle(formats[i], handles[i].second);
            if (error) *error = "clipboard format could not be reconstructed";
            return false;
        }
        handles.emplace_back(id_to_set, handle);
    }
    if (!owner_ || !OpenClipboard(static_cast<HWND>(owner_))) {
        for (size_t i = 0; i < handles.size(); ++i) free_handle(formats[i], handles[i].second);
        if (error) *error = "system clipboard is busy";
        return false;
    }
    if (!EmptyClipboard()) {
        CloseClipboard();
        for (size_t i = 0; i < handles.size(); ++i) free_handle(formats[i], handles[i].second);
        if (error) *error = "system clipboard could not be cleared";
        return false;
    }
    bool ok = true;
    for (size_t i = 0; i < handles.size(); ++i) {
        if (SetClipboardData(handles[i].first, handles[i].second)) handles[i].second = nullptr;
        else ok = false;
    }
    CloseClipboard();
    own_sequence_ = GetClipboardSequenceNumber();
    last_restored_id_ = ok ? id : 0;
    pending_sequence_ = 0;
    for (size_t i = 0; i < handles.size(); ++i) free_handle(formats[i], handles[i].second);
    if (!ok && error) *error = "some clipboard formats could not be restored";
    return ok;
}

bool ClipboardHistory::remove(int64_t id, std::string* error) {
    std::lock_guard lock(mutex_);
    if (id == last_restored_id_) last_restored_id_ = 0;
    SqliteStatement stmt(db_.get(), "DELETE FROM clipboard_items WHERE id=?");
    if (!stmt.valid()) { if (error) *error = db_.error(); return false; }
    sqlite3_bind_int64(stmt.get(), 1, id);
    if (sqlite3_step(stmt.get()) == SQLITE_DONE) return sqlite3_changes(db_.get()) != 0;
    if (error) *error = db_.error(); return false;
}

bool ClipboardHistory::clear(std::string* error) {
    std::lock_guard lock(mutex_);
    last_restored_id_ = 0;
    return db_.exec("DELETE FROM clipboard_items", error);
}

bool ClipboardHistory::put_format(int64_t id, uint32_t format, const std::string& name,
    const std::string& kind, const std::string& base64, std::string* error) {
    std::string bytes;
    if (!format || !decode(base64, bytes) || bytes.empty() ||
        (kind != "memory" && kind != "bitmap" && kind != "enhmetafile" && kind != "metafile" && kind != "palette")) {
        if (error) *error = "invalid clipboard format or base64 data"; return false;
    }
    std::lock_guard lock(mutex_);
    if (id == last_restored_id_) last_restored_id_ = 0;
    SqliteStatement stmt(db_.get(), "INSERT INTO clipboard_formats(item_id,format,name,kind,data) SELECT id,?,?,?,? FROM clipboard_items WHERE id=? ON CONFLICT(item_id,format) DO UPDATE SET name=excluded.name,kind=excluded.kind,data=excluded.data");
    if (!stmt.valid()) { if (error) *error = db_.error(); return false; }
    sqlite3_bind_int(stmt.get(), 1, format);
    sqlite3_bind_text(stmt.get(), 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 3, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_blob64(stmt.get(), 4, bytes.data(), bytes.size(), SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt.get(), 5, id);
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) { if (error) *error = db_.error(); return false; }
    if (sqlite3_changes(db_.get()) == 0) { if (error) *error = "clipboard item was not found"; return false; }
    if (format == CF_UNICODETEXT && kind == "memory") {
        const auto preview = text_preview({FormatData{format, name, kind, bytes}});
        SqliteStatement update(db_.get(), "UPDATE clipboard_items SET preview=?,display_format='text' WHERE id=?");
        sqlite3_bind_text(update.get(), 1, preview.c_str(), static_cast<int>(preview.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(update.get(), 2, id);
        if (sqlite3_step(update.get()) != SQLITE_DONE) { if (error) *error = db_.error(); return false; }
    }
    return true;
}

bool ClipboardHistory::remove_format(int64_t id, uint32_t format, std::string* error) {
    std::lock_guard lock(mutex_);
    if (id == last_restored_id_) last_restored_id_ = 0;
    SqliteStatement stmt(db_.get(), "DELETE FROM clipboard_formats WHERE item_id=? AND format=? AND (SELECT COUNT(*) FROM clipboard_formats WHERE item_id=?)>1");
    if (!stmt.valid()) { if (error) *error = db_.error(); return false; }
    sqlite3_bind_int64(stmt.get(), 1, id); sqlite3_bind_int(stmt.get(), 2, format); sqlite3_bind_int64(stmt.get(), 3, id);
    if (sqlite3_step(stmt.get()) == SQLITE_DONE) return sqlite3_changes(db_.get()) != 0;
    if (error) *error = db_.error(); return false;
}

bool ClipboardHistory::prune(uint32_t days, std::string* error) {
    std::lock_guard lock(mutex_);
    SqliteStatement stmt(db_.get(), "DELETE FROM clipboard_items WHERE copied_at < ?");
    if (!stmt.valid()) { if (error) *error = db_.error(); return false; }
    sqlite3_bind_int64(stmt.get(), 1, now_ms() - static_cast<int64_t>(days) * 86400000);
    if (sqlite3_step(stmt.get()) == SQLITE_DONE) return true;
    if (error) *error = db_.error(); return false;
}

std::string ClipboardHistory::encode(const void* data, size_t size) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::string result;
    result.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t bits = (static_cast<uint32_t>(bytes[i]) << 16) |
            (i + 1 < size ? static_cast<uint32_t>(bytes[i + 1]) << 8 : 0) |
            (i + 2 < size ? bytes[i + 2] : 0);
        result += alphabet[(bits >> 18) & 63]; result += alphabet[(bits >> 12) & 63];
        result += i + 1 < size ? alphabet[(bits >> 6) & 63] : '=';
        result += i + 2 < size ? alphabet[bits & 63] : '=';
    }
    return result;
}

bool ClipboardHistory::decode(const std::string& text, std::string& bytes) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (text.size() % 4) return false;
    bytes.clear(); bytes.reserve(text.size() / 4 * 3);
    for (size_t i = 0; i < text.size(); i += 4) {
        uint32_t bits = 0;
        for (size_t j = 0; j < 4; ++j) {
            const char c = text[i + j];
            if (c == '=' && i + 4 == text.size() && j >= 2) { bits <<= 6; continue; }
            const char* found = std::strchr(alphabet, c);
            if (!found) return false;
            bits = (bits << 6) | static_cast<uint32_t>(found - alphabet);
        }
        bytes += static_cast<char>(bits >> 16);
        if (text[i + 2] != '=') bytes += static_cast<char>(bits >> 8);
        if (text[i + 3] != '=') bytes += static_cast<char>(bits);
    }
    return true;
}

} // namespace overlay
