#include <overlay/clipboard_history.h>
#include <overlay/clipboard_content.h>
#include <overlay/command_registry.h>
#include <overlay/shared_buffer_manager.h>
#include <overlay/sqlite_store.h>
#include <windows.h>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <iostream>

int main() {
    // Fixtures live in a private history database; never replace user clipboard.
    const auto path = std::filesystem::temp_directory_path() /
        ("overlay-media-" + std::to_string(GetCurrentProcessId()) + ".db");
    std::string error;
    {
        overlay::ClipboardHistory history;
        overlay::SharedBufferManager buffers;
        history.set_buffers(&buffers);
        history.set_path(path); assert(history.load(&error));
        overlay::SqliteStore db; assert(db.open(path, &error));
        assert(db.exec("INSERT INTO clipboard_items(id,copied_at,preview,display_format) VALUES(1,1,'[Image]','png'),(2,2,'preview','text'),(3,3,'[Image]','png')", &error));
        BITMAPINFOHEADER header{};
        header.biSize = sizeof(header); header.biWidth = 2; header.biHeight = 2;
        header.biPlanes = 1; header.biBitCount = 24; header.biSizeImage = 16;
        std::string dib(sizeof(header) + 16, '\0');
        std::memcpy(dib.data(), &header, sizeof(header));
        const unsigned char pixels[16] = {0,0,255,0,255,0,0,0,255,0,0,255,255,255,0,0};
        std::memcpy(dib.data()+sizeof(header), pixels, sizeof(pixels));
        assert(history.put_format(1, CF_DIB, "", "memory", overlay::ClipboardHistory::encode(dib.data(), dib.size()), &error));
        auto image = history.read_content(1);
        assert(image["metadata"]["hasImage"] == true);
        assert(image["metadata"]["width"] == 2 && image["metadata"]["height"] == 2);
        assert(image["content"][0]["type"] == "image");
        assert(image["content"][0]["mimeType"] == "image/png");
        std::string png;
        assert(overlay::ClipboardHistory::decode(image["content"][0]["data"], png));
        assert(png.starts_with("\x89PNG\r\n\x1a\n"));
        assert(history.put_format(3, 49152, "PNG", "memory", image["content"][0]["data"], &error));
        assert(history.read_content(3)["metadata"]["hasImage"] == true);
        const std::wstring text(3000, L'\u6587');
        assert(history.put_format(2, CF_UNICODETEXT, "", "memory", overlay::ClipboardHistory::encode(text.c_str(), (text.size()+1)*sizeof(wchar_t)), &error));
        const auto readable = history.read_content(2);
        assert(readable["content"][0]["text"].get<std::string>().size() == 9000);
        assert(history.get(2)["textData"].get<std::string>().size() == 6000);
        assert(history.read_content(999).is_null());
        std::string out; uint32_t width{}, height{}; bool resized{};
        assert(!overlay::clipboard_image_png("broken", true, 2048, out, width, height, resized, error));
        auto broken = dib; reinterpret_cast<BITMAPINFOHEADER*>(broken.data())->biWidth = LONG_MAX;
        assert(!overlay::clipboard_image_png(broken, true, 2048, out, width, height, resized, error));
        assert(!overlay::clipboard_image_png(png, false, 0, out, width, height, resized, error));
        // Downscaling is bounded, observable and preserves the aspect ratio.
        header.biWidth = 512; header.biHeight = -256; header.biSizeImage = 512*256*3;
        dib.assign(sizeof(header)+header.biSizeImage, '\x7f');std::memcpy(dib.data(),&header,sizeof(header));
        assert(overlay::clipboard_image_png(dib,true,256,out,width,height,resized,error));
        assert(width==256 && height==128 && resized);
        overlay::CommandRegistry commands; history.register_commands(commands);
        const auto response=commands.execute("overlay.clipboard.read", R"({"id":1})");
        assert(response.code == OVL_OK);
        assert(commands.execute("overlay.clipboard.read", R"({"id":1,"maxImageDimension":-1})").code != OVL_OK);
        assert(commands.execute("overlay.clipboard.read", R"({"id":999})").code == OVL_NOT_FOUND);
        const auto exported=commands.execute("overlay.clipboard.export", R"({"id":1})");
        assert(exported.code==OVL_OK);
        const auto attachment=nlohmann::json::parse(exported.json).at("attachments").at(0);
        assert(!attachment.contains("data") && attachment.at("kind")=="image" && attachment.at("consumeBuffer")==true);
        const auto buffer_id=attachment.at("bufferId").get<uint64_t>();
        assert(nlohmann::json::parse(exported.json).at("bufferIds")==nlohmann::json::array({buffer_id}));
        const auto bytes=buffers.read(buffer_id,0,buffers.query(buffer_id)->size);
        assert(bytes && std::string(bytes->begin(),bytes->end())==png);
        assert(buffers.release(buffer_id));
        const auto newest=commands.execute("overlay.clipboard.export", "{}");
        assert(newest.code==OVL_OK && nlohmann::json::parse(newest.json).at("metadata").at("id")=="3");
        assert(commands.execute("overlay.clipboard.export", R"({"id":999})").code==OVL_NOT_FOUND);
    }
    std::filesystem::remove(path);
    std::cout << "PASS clipboard PNG/DIB, full Unicode, bounds, scaling and owner-declared contracts\n";
}
