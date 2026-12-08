#include <overlay/control_server.h>
#include <overlay/clipboard_history.h>
#include <windows.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cassert>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <mutex>
#include <atomic>
#include <thread>

using json = nlohmann::json;
using Microsoft::WRL::ComPtr;
namespace {
void require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }
void check(HRESULT result) { require(SUCCEEDED(result), "WIC decode failed"); }
json call(overlay::ControlPlane& control, const std::string& name, const json& args = json::object()) {
    const auto result = control.execute(name, args.dump());
    require(result.code == OVL_OK, name + ": " + result.error);
    return json::parse(result.json);
}
std::vector<uint32_t> noise(720 * 720);
LRESULT CALLBACK paint(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message != WM_PAINT) return DefWindowProcW(window, message, wparam, lparam);
    PAINTSTRUCT paint{};const auto dc = BeginPaint(window, &paint);
    BITMAPINFO info{};info.bmiHeader = {sizeof(BITMAPINFOHEADER), 720, -720, 1, 32, BI_RGB};
    SetDIBitsToDevice(dc, 0, 0, 720, 720, 0, 0, 0, 720, noise.data(), &info, DIB_RGB_COLORS);
    RECT center{320, 320, 400, 400};const auto brush = CreateSolidBrush(RGB(0,255,0));
    FillRect(dc, &center, brush);DeleteObject(brush);EndPaint(window, &paint);return 0;
}
struct TestWindow {
    HWND window{};
    ~TestWindow() { if (window) DestroyWindow(window); }
};
void decode(const std::vector<uint8_t>& png, uint32_t width, uint32_t height, int x = -1, int y = -1) {
    ComPtr<IWICImagingFactory> factory;ComPtr<IWICStream> stream;ComPtr<IWICBitmapDecoder> decoder;ComPtr<IWICBitmapFrameDecode> frame;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    check(factory->CreateStream(&stream));check(stream->InitializeFromMemory(const_cast<BYTE*>(png.data()), static_cast<DWORD>(png.size())));
    check(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder));check(decoder->GetFrame(0, &frame));
    UINT w{}, h{};check(frame->GetSize(&w, &h));require(w == width && h == height, "PNG dimensions differ from metadata");
    if (x >= 0) {
        ComPtr<IWICFormatConverter> converter;check(factory->CreateFormatConverter(&converter));
        check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
        BYTE pixel[4]{};WICRect rect{x,y,1,1};check(converter->CopyPixels(&rect,4,4,pixel));
        require(pixel[1] > 240 && pixel[0] < 15 && pixel[2] < 15 && pixel[3] == 255, "Screenshot did not capture the opaque green fixture");
    }
}
}

int main(int argc, char** argv) {
    try {
        overlay::ControlPlane control;
        std::string error;
        require(control.plugins().load(SYSTEM_PLUGIN_DIR, "system", "0.1.0", &error), error);
        if (argc == 3 && std::string_view(argv[1]) == "--serve") {
            const auto root=std::filesystem::path(argv[2]);
            // Real providers and sequence executor, isolated profile and a
            // delivery sink. Never read or overwrite the user's clipboard.
            overlay::ClipboardHistory history;history.set_path(root/"history.db");
            history.set_buffers(&control.shared_buffers());require(history.load(&error),error);
            overlay::SqliteStore db;require(db.open(root/"history.db",&error),error);
            require(db.exec("INSERT INTO clipboard_items(id,copied_at,preview,display_format) VALUES(1,1,'preview','text'),(2,2,'newest preview','text')",&error),error);
            for(const auto id:{1,2}) {
                const std::wstring text=id==1?L"older clipboard fixture":L"newest clipboard fixture";
                require(history.put_format(id,CF_UNICODETEXT,"","memory",overlay::ClipboardHistory::encode(text.c_str(),(text.size()+1)*sizeof(wchar_t)),&error),error);
            }
            history.register_commands(control.commands());
            json delivered=json::array();std::mutex delivery_mutex;
            control.commands().register_command({"overlay.profile.list","Isolated fixture profile",0},[&](const std::string&){return overlay::CommandResult{OVL_OK,json{{"databasePath",(root/"profile.db").string()}}.dump(),{}};},0);
            control.commands().register_command({"overlay.plugin.settings.register","Fixture settings",0},[](const std::string&){return overlay::CommandResult{OVL_OK,"{}",{}};},0);
            control.commands().register_command({"test.target","Record delivered answer",0},[&](const std::string& args){std::lock_guard lock(delivery_mutex);delivered.push_back(json::parse(args));return overlay::CommandResult{OVL_OK,"{}",{}};},0);
            control.commands().register_command({"test.deliveries","Read recorded answers",0},[&](const std::string&){std::lock_guard lock(delivery_mutex);return overlay::CommandResult{OVL_OK,delivered.dump(),{}};},0);
            const auto source=std::filesystem::path(OVERLAY_SOURCE_DIR);
            control.script_plugins().set_runner_path(source/"src/script/plugin_runner.mjs");
            require(control.script_plugins().load(source/"plugins/clipboard_actions","clipboard-actions","0.1.0",&error),error);
            for(const auto& binding:call(control,"overlay.hotkey.list").at("bindings"))
                require(binding.at("available")==false,"Missing providers must disable the chain, not prevent preset activation");
            for(const auto& [folder,id]:{std::pair{"command_templates","command-templates"},std::pair{"acp","acp"}})
                require(control.script_plugins().load(source/"plugins"/folder,id,"0.1.0",&error),error);
            control.bind_main_thread();
            overlay::ControlServer server(control);require(server.start(0, &error), error);
            std::atomic<bool> done=false;
            std::jthread input([&]{std::string line;std::getline(std::cin,line);done=true;});
            std::cout << server.port() << std::endl;
            while(!done){control.drain_main_thread_tasks();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            server.stop();
            for(const auto* id:{"clipboard-actions","acp","command-templates"})require(control.script_plugins().stop(id,&error),error);
            return 0;
        }
        const auto description = call(control, "overlay.commands.describe", {{"name","system.screenshot"}});
        require(description.at("owner") == "system" && description.contains("outputSchema"), "Native owner and schemas");
        for (const auto& args : {json{{"target","invalid"}},json{{"maxImageDimension",0}},json{{"maxImageDimension",4097}},json{{"unexpected",true}}})
            require(control.execute("system.screenshot",args.dump()).code == OVL_INVALID_ARGUMENT, "Invalid input must be rejected");
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const auto focus = GetForegroundWindow();const auto clipboard = GetClipboardSequenceNumber();
        uint32_t seed=42;for(auto& pixel:noise){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;pixel=seed;}
        WNDCLASSW type{};type.lpfnWndProc=paint;type.hInstance=GetModuleHandleW(nullptr);type.lpszClassName=L"OverlayScreenshotFixture";
        require(RegisterClassW(&type)!=0,"Register fixture window");
        TestWindow fixture;
        fixture.window=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,type.lpszClassName,L"Screenshot test",WS_POPUP,40,40,720,720,nullptr,nullptr,type.hInstance,nullptr);
        require(fixture.window!=nullptr,"Create fixture window");ShowWindow(fixture.window,SW_SHOWNOACTIVATE);UpdateWindow(fixture.window);
        Sleep(150);
        int chunks=0;bool fail_append=false;
        control.plugins().set_command_executor([&](const std::string& caller,const std::string& name,const std::string& args,std::stop_token stop){
            if(name=="overlay.buffer.append"){
                ++chunks;if(fail_append)return overlay::CommandResult{OVL_BUSY,{},"Injected upload failure"};
            }
            return control.execute_on_main(name,args,stop,caller);
        });
        const auto screenshot=call(control,"system.screenshot",{{"target","primary"},{"maxImageDimension",4096}});
        const auto& meta=screenshot.at("metadata");const auto id=screenshot.at("attachments")[0].at("bufferId").get<uint64_t>();
        require(screenshot.at("bufferIds")==json::array({id}),"Expose all acquired buffers for sequence cleanup");
        const auto buffer=control.shared_buffers().query(id);require(buffer.has_value(),"Missing PNG buffer");
        const auto bytes=control.shared_buffers().read(id,0,buffer->size);require(bytes.has_value(),"Cannot read PNG");
        const auto width=meta.at("width").get<uint32_t>(),height=meta.at("height").get<uint32_t>();
        decode(*bytes,width,height,400*width/meta.at("sourceWidth").get<uint32_t>(),400*height/meta.at("sourceHeight").get<uint32_t>());
        require(chunks>0,"Fixture must exercise chunked upload");require(meta.at("bytes")==bytes->size(),"PNG byte metadata");
        require(control.shared_buffers().release(id),"Release attachment");
        fail_append=true;const auto failure=control.execute("system.screenshot",R"({"target":"primary","maxImageDimension":4096})");
        require(failure.code==OVL_BUSY&&failure.error=="Injected upload failure","Preserve upload error");
        require(control.shared_buffers().list("system").empty(),"Failed upload leaked buffer");fail_append=false;
        const auto handles=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
        for(const auto* target:{"cursor","primary","desktop"}){
            const auto image=call(control,"system.screenshot",{{"target",target},{"maxImageDimension",256}});
            const auto& m=image.at("metadata");const auto attachment=image.at("attachments")[0];const auto buffer_id=attachment.at("bufferId").get<uint64_t>();
            const auto info=control.shared_buffers().query(buffer_id);const auto data=control.shared_buffers().read(buffer_id,0,info->size);
            require(std::max(m.at("width").get<int>(),m.at("height").get<int>())==256,"Downscale bound");
            require(attachment.at("consumeBuffer")==true,"Transfer ownership to ACP");decode(*data,m.at("width"),m.at("height"));
            require(control.shared_buffers().release(buffer_id),"Release resized image");
        }
        // Resolve the actual active top-level window independently, without
        // activating our fixture or switching the user's current application.
        const auto foreground=GetForegroundWindow();
        require(foreground&&foreground!=GetShellWindow()&&!IsIconic(foreground),"Foreground test requires a visible active application");
        RECT frame{};check(DwmGetWindowAttribute(foreground,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame)));
        const LONG left=GetSystemMetrics(SM_XVIRTUALSCREEN),top=GetSystemMetrics(SM_YVIRTUALSCREEN);
        const RECT desktop{left,top,left+GetSystemMetrics(SM_CXVIRTUALSCREEN),top+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        RECT expected{};require(IntersectRect(&expected,&frame,&desktop)!=0,"Active application must be on screen");
        const auto window_image=call(control,"system.screenshot",{{"target","foreground"},{"maxImageDimension",256}});
        const auto& window_meta=window_image.at("metadata");
        require(window_meta.at("target")=="foreground"&&window_meta.at("x")==expected.left&&window_meta.at("y")==expected.top,"Wrong foreground capture origin");
        require(window_meta.at("sourceWidth")==expected.right-expected.left&&window_meta.at("sourceHeight")==expected.bottom-expected.top,"Foreground capture must crop to window bounds");
        const auto window_id=window_image.at("attachments")[0].at("bufferId").get<uint64_t>();
        const auto window_buffer=control.shared_buffers().query(window_id);
        const auto window_png=control.shared_buffers().read(window_id,0,window_buffer->size);
        decode(*window_png,window_meta.at("width"),window_meta.at("height"));
        require(control.shared_buffers().release(window_id),"Release window attachment");
        require(GetForegroundWindow()==foreground,"Window capture changed focus");
        require(GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS)<=handles,"Capture leaked GDI resources");
        require(GetForegroundWindow()==focus,"Screenshot changed focus");require(GetClipboardSequenceNumber()==clipboard,"Screenshot changed clipboard");
        require(control.plugins().stop("system",&error),error);
        require(control.execute("system.screenshot","{}").code==OVL_NOT_FOUND,"Command survived unload");
        require(control.plugins().load(SYSTEM_PLUGIN_DIR,"system","0.1.0",&error),error);
        call(control,"overlay.commands.describe",{{"name","system.screenshot"}});
        CoUninitialize();
        std::cout << "PASS native capture pixels, foreground window bounds, PNG decode, scaling, chunk transfer, error cleanup, focus/clipboard, GDI lifetime and reload\n";
    } catch(const std::exception& e) { std::cerr << e.what() << '\n';return 1; }
}
