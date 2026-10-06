#include "session.h"
#include <functional>
#include <memory>
#include <overlay/abi.h>
#include <stdexcept>

namespace {
ovl_string str(const std::string &s) { return {s.data(), static_cast<uint32_t>(s.size())}; }
std::string string(ovl_string s) { return s.data ? std::string(s.data, s.size) : ""; }
void check(ovl_result result) {
  if (result.code != OVL_OK)
    throw std::runtime_error(string(result.message));
}
struct Command {
  std::function<json(const json &)> invoke;
  ovl_plugin_registration registration{};
};
struct Plugin {
  const ovl_host_api *host;
  std::string id;
  Session session;
  ovl_page_create_response captions{}, settings{};
  std::vector<std::unique_ptr<Command>> commands;
  explicit Plugin(const ovl_plugin_context &c)
      : host(c.host), id(string(c.plugin_id)),
        session(std::filesystem::u8path(string(c.package_root)),
                std::filesystem::u8path(string(c.data_root))) {}
  json query(const std::string &name, const json &arguments) {
    const auto args = arguments.dump();
    ovl_string response{};
    auto result = host->query_json(host, str(name), str(args), &response);
    const auto value = string(response);
    if (response.data)
      host->free_string(host, response);
    check(result);
    return value.empty() ? json() : json::parse(value);
  }
  json show(bool config) {
    auto &page = config ? settings : captions;
    // Users can close a View using the host editor. Recreate that page on next
    // open.
    if (page.page) {
      auto inventory = query("overlay.runtime.inventory", json::object());
      bool exists = false;
      for (const auto &v : inventory.at("views"))
        if (v.at("id") == page.view)
          exists = true;
      if (!exists) {
        destroy(page);
        page = {};
      }
    }
    if (!page.page) {
      const std::string url =
          "ovl-plugin://" + id + "/web/" + (config ? "settings.html" : "captions.html");
      const uint32_t width = config ? 760 : 640, height = config ? 820 : 650;
      ovl_page_create_request request{sizeof(request),
                                      OVL_ABI_VERSION,
                                      str(url),
                                      width,
                                      height,
                                      0,
                                      config ? 720.0f : 60.0f,
                                      60,
                                      100,
                                      float(width),
                                      float(height),
                                      1,
                                      session.config().value("topmost", true) ? OVL_PAGE_TOPMOST
                                                                              : 0u};
      page.size = sizeof(page);
      page.version = OVL_ABI_VERSION;
      check(host->create_page(host, &request, &page));
      query("overlay.view.state.bind",
            {{"view", page.view}, {"key", config ? "settings" : "captions"}});
    }
    query("overlay.plugin.page.view.update", {{"page", page.page},
                                              {"visible", true},
                                              {"interactive", true},
                                              {"topmost", session.config()["topmost"]}});
    query("overlay.focus.set", {{"view", page.view}});
    return {{"page", page.page}, {"view", page.view}, {"output", page.output}};
  }
  json hide(bool config) {
    auto &page = config ? settings : captions;
    if (page.page)
      query("overlay.plugin.page.view.update", {{"page", page.page}, {"visible", false}});
    return {{"hidden", true}};
  }
  void destroy(ovl_page_create_response &page) {
    if (!page.page)
      return;
    ovl_page_destroy_request request{sizeof(request), OVL_ABI_VERSION, page.page,
                                     page.surface,    page.node,       page.view};
    host->destroy_page(host, &request);
    page = {};
  }
  ~Plugin() {
    for (auto &c : commands)
      host->unregister(host, c->registration);
    destroy(settings);
    destroy(captions);
    // Session's worker only touches the inference library, never the host.
  }
  void add(const std::string &name, const std::string &summary,
           std::function<json(const json &)> invoke, json properties = json::object(),
           json required = json::array(), bool internal = false) {
    auto command = std::make_unique<Command>();
    command->invoke = std::move(invoke);
    const auto input = json{
        {"type", "object"},
        {"properties", properties},
        {"required", required},
        {"additionalProperties",
         false}}.dump();
    const std::string output = R"({"type":["object","array"]})", category = "实时字幕";
    ovl_command_description description{sizeof(description),
                                        OVL_ABI_VERSION,
                                        str(name),
                                        str(summary),
                                        0,
                                        str(input),
                                        str(output),
                                        internal ? OVL_COMMAND_INTERNAL : 0u,
                                        str(category)};
    check(host->register_command(
        host, &description,
        [](void *state, const ovl_command_request *request,
           ovl_command_response *response) -> ovl_result {
          thread_local std::string result, error;
          try {
            auto args = string(request->arguments_json);
            result = static_cast<Command *>(state)
                         ->invoke(args.empty() ? json::object() : json::parse(args))
                         .dump();
            response->code = OVL_OK;
            response->result_json = str(result);
            response->error_message = {};
            return {OVL_OK, {}};
          } catch (const std::exception &e) {
            error = e.what();
            response->code = OVL_INVALID_ARGUMENT;
            response->error_message = str(error);
            return {OVL_INVALID_ARGUMENT, str(error)};
          } catch (...) {
            error = "Native caption plugin error";
            response->code = OVL_INTERNAL_ERROR;
            response->error_message = str(error);
            return {OVL_INTERNAL_ERROR, str(error)};
          }
        },
        command.get(), &command->registration));
    commands.push_back(std::move(command));
  }
  void install() {
    add("captions.show", "显示并聚焦实时字幕", [this](auto &) { return show(false); });
    add("captions.hide", "隐藏字幕（继续识别）", [this](auto &) { return hide(false); });
    add("captions.settings.open", "打开独立的字幕配置 Overlay",
        [this](auto &) { return show(true); });
    add("captions.settings.close", "隐藏字幕配置 Overlay", [this](auto &) { return hide(true); });
    add("captions.config.get", "读取字幕配置", [this](auto &) { return session.config(); });
    add("captions.config.set", "保存字幕配置",
        [this](auto &a) {
          auto c = session.configure(a.at("config"));
          for (auto *p : {&captions, &settings})
            if (p->page)
              query("overlay.plugin.page.view.update",
                    {{"page", p->page}, {"topmost", c["topmost"]}});
          return c;
        },
        {{"config", {{"type", "object"}}}}, {"config"});
    add("captions.services.disable", "立即关闭可选服务，本地识别继续",
        [this](auto &a) { return session.disable_service(a.value("service", "all")); },
        {{"service", {{"type", "string"}, {"enum", {"asr", "llm", "all"}}}}});
    add("captions.revision.select", "查看候选后采用或恢复字幕版本",
        [this](auto &a) { return session.select_revision(a.at("key"), a.at("source")); },
        {{"key", {{"type", "string"}}},
         {"source", {{"type", "string"}, {"enum", {"local", "cloud", "auto"}}}}},
        {"key", "source"});
    add("captions.devices", "枚举麦克风和扬声器回环设备",
        [this](auto &) { return session.devices(); });
    add("captions.rows.merge", "将字幕行合并到本通道下一句",
        [this](auto &a) { return session.merge_row(a.at("key"), a.at("next")); },
        {{"key", {{"type", "string"}, {"minLength", 1}, {"maxLength", 512}}},
         {"next", {{"type", "string"}, {"minLength", 1}, {"maxLength", 512}}}}, {"key", "next"});
    add("captions.rows.split", "撤销该行的手动合并，保留云端句子分行",
        [this](auto &a) { return session.split_row(a.at("key")); },
        {{"key", {{"type", "string"}, {"minLength", 1}, {"maxLength", 512}}}}, {"key"});
    add("captions.status", "读取识别状态与每个通道的性能统计",
        [this](auto &) { return session.get_status(); });
    add(
        "captions.snapshot", "读取字幕增量和识别状态",
        [this](auto &a) { return session.snapshot(a.value("after", uint64_t{0})); },
        {{"after", {{"type", "integer"}, {"minimum", 0}}}}, json::array(), true);
    add("captions.start", "开始选定设备的并行识别", [this](auto &) { return session.start(); });
    add("captions.stop", "停止采集并完成队列中的识别", [this](auto &) { return session.stop(); });
    add("captions.clear", "清空已停止的字幕显示", [this](auto &) { return session.clear(); });
    add("captions.speaker.rename", "为当前会话的说话人设置名称",
        [this](auto &a) { return session.rename(a.at("key"), a.at("name")); },
        {{"key", {{"type", "string"}, {"minLength", 1}, {"maxLength", 200}}},
         {"name", {{"type", "string"}, {"maxLength", 120}}}},
        {"key", "name"});
    add("captions.export", "导出本次会话字幕",
        [this](auto &a) { return session.export_session(a.value("format", "txt")); },
        {{"format", {{"type", "string"}, {"enum", {"txt", "srt", "json"}}}}});
    add("captions.replay", "按真实时间并行回放 PCM16 WAV 进行识别测试",
        [this](auto &a) { return session.start(a); },
        {{"files",
          {{"type", "array"},
           {"minItems", 1},
           {"maxItems", 8},
           {"items", {{"type", "string"}, {"minLength", 1}}}}}},
        {"files"});
    query("overlay.plugin.settings.register", {{"url", "ovl-plugin://" + id + "/web/settings.html"},
                                               {"openCommand", "captions.settings.open"},
                                               {"closeCommand", "captions.settings.close"}});
  }
};
void OVL_ABI_CALL stop(void *state) { delete static_cast<Plugin *>(state); }
} // namespace
extern "C" OVL_ABI_EXPORT ovl_result OVL_ABI_CALL overlay_plugin_entry(
    const ovl_plugin_context *context, void **state, ovl_plugin_stop_fn *stop_callback) {
  thread_local std::string error;
  if (!context || context->size < sizeof(*context) || context->version != OVL_ABI_VERSION ||
      !context->host || !state || !stop_callback)
    return {OVL_VERSION_MISMATCH, {"invalid plugin context", 22}};
  try {
    auto plugin = std::make_unique<Plugin>(*context);
    *state = plugin.get();
    *stop_callback = stop;
    auto *owned = plugin.release(); // Host invokes stop even if registration later fails.
    owned->install();
    owned->show(false);
    return {OVL_OK, {}};
  } catch (const std::exception &e) {
    error = e.what();
    return {OVL_INTERNAL_ERROR, str(error)};
  }
}
