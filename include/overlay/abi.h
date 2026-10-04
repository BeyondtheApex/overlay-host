#pragma once

#include <stdint.h>

#if defined(_WIN32)
#define OVL_ABI_EXPORT __declspec(dllexport)
#define OVL_ABI_CALL __cdecl
#else
#define OVL_ABI_EXPORT __attribute__((visibility("default")))
#define OVL_ABI_CALL
#endif

#define OVL_ABI_VERSION 1u

typedef uint64_t ovl_id;

typedef struct ovl_string {
    const char* data;
    uint32_t size;
} ovl_string;

typedef struct ovl_blob {
    const void* data;
    uint64_t size;
} ovl_blob;

// Stable values used in ovl_input_event.kind/domain. Keep these in the ABI so
// plugins do not have to duplicate host-side C++ enum values.
#define OVL_INPUT_KIND_KEYBOARD 4u
#define OVL_INPUT_FLAG_TEXT_TARGET (1u << 16)
#define OVL_INPUT_FLAG_REPEAT (1u << 17)
#define OVL_INPUT_FLAG_COMPOSING (1u << 18)
#define OVL_INPUT_FLAG_CANDIDATES (1u << 19)
#define OVL_INPUT_DOMAIN_NATIVE_WINDOW 0u
#define OVL_INPUT_DOMAIN_DESKTOP_OVERLAY 1u

typedef enum ovl_result_code {
    OVL_OK = 0,
    OVL_INVALID_ARGUMENT = 1,
    OVL_NOT_FOUND = 2,
    OVL_ALREADY_EXISTS = 3,
    OVL_BUSY = 4,
    OVL_UNSUPPORTED = 5,
    OVL_VERSION_MISMATCH = 6,
    OVL_INTERNAL_ERROR = 7
} ovl_result_code;

typedef struct ovl_result {
    uint32_t code;
    ovl_string message;
} ovl_result;

typedef struct ovl_command_description {
    uint32_t size;
    uint32_t version;
    ovl_string name;
    ovl_string summary;
    uint32_t flags;
    // JSON Schema Draft 7 contracts supplied by the command owner. Appended
    // and optional for ABI compatibility; the host does not infer fields
    // from command names. New commands should declare their input schema.
    ovl_string input_schema_json;
    ovl_string output_schema_json;
    // Optional purpose bits (zero keeps legacy public user-command behavior).
    uint32_t purpose;
    ovl_string category;
} ovl_command_description;

// The command accepts one JSON boolean as its complete arguments value.
#define OVL_COMMAND_ARGUMENT_BOOL 1u
#define OVL_COMMAND_INTERNAL 1u
#define OVL_COMMAND_NO_TOOL 2u
#define OVL_COMMAND_INPUT_METHOD 4u

typedef struct ovl_command_request {
    uint32_t size;
    uint32_t version;
    ovl_string arguments_json;
    ovl_id request_id;
} ovl_command_request;

typedef struct ovl_command_response {
    uint32_t size;
    uint32_t version;
    uint32_t code;
    ovl_string result_json;
    ovl_string error_message;
} ovl_command_response;

typedef struct ovl_host_api ovl_host_api;
typedef struct ovl_plugin_context ovl_plugin_context;

typedef void* ovl_plugin_registration;
typedef void (OVL_ABI_CALL* ovl_plugin_stop_fn)(void* plugin_state);
typedef ovl_result (OVL_ABI_CALL* ovl_command_handler_fn)(
    void* plugin_state,
    const ovl_command_request* request,
    ovl_command_response* response);

typedef struct ovl_input_event {
    uint32_t size;
    uint32_t version;
    uint32_t kind;
    uint32_t flags;
    uint32_t code;
    int32_t value_x;
    int32_t value_y;
    uint64_t timestamp;
    uint32_t modifiers;
    uint32_t pressed;
    // Appended target metadata. Older plugins can ignore fields beyond their
    // compiled struct size; new plugins use these ids to route overlay input.
    ovl_id output;
    ovl_id view;
    ovl_id page;
    uint32_t domain;
    // UTF-8 character produced by the active keyboard layout for this raw
    // keydown. Empty for non-printable keys and keyup events.
    ovl_string text;
} ovl_input_event;

typedef ovl_result (OVL_ABI_CALL* ovl_input_handler_fn)(
    void* plugin_state, const ovl_input_event* event, uint32_t* handled);

typedef struct ovl_input_subscription_request {
    uint32_t size;
    uint32_t version;
    uint32_t event_mask;
    int32_t priority;
    uint32_t consume;
    ovl_input_handler_fn handler;
    void* plugin_state;
} ovl_input_subscription_request;

typedef struct ovl_hotkey_registration_request {
    uint32_t size;
    uint32_t version;
    uint32_t virtual_key;
    uint32_t modifiers;
    int32_t priority;
    uint32_t consume;
    ovl_input_handler_fn handler;
    void* plugin_state;
} ovl_hotkey_registration_request;

typedef struct ovl_input_focus_request {
    uint32_t size;
    uint32_t version;
    ovl_id target;
    ovl_id output;
    ovl_id view;
    ovl_id page;
    uint32_t domain;
} ovl_input_focus_request;

typedef struct ovl_input_text_request {
    uint32_t size;
    uint32_t version;
    ovl_id output;
    ovl_id view;
    ovl_id page;
    ovl_string text;
} ovl_input_text_request;

typedef struct ovl_input_composition_request {
    uint32_t size;
    uint32_t version;
    ovl_id output;
    ovl_id view;
    ovl_id page;
    ovl_string text;
    int32_t selection_start;
    int32_t selection_end;
    uint32_t commit;
} ovl_input_composition_request;

typedef struct ovl_input_candidate_request {
    uint32_t size;
    uint32_t version;
    ovl_id output;
    ovl_id view;
    ovl_id page;
    ovl_string candidates_json;
    uint32_t highlighted_index;
} ovl_input_candidate_request;

typedef struct ovl_input_method_registration_request {
    uint32_t size;
    uint32_t version;
    int32_t priority;
    uint32_t consume;
    ovl_input_handler_fn handler;
    void* plugin_state;
    // Optional UI Page owned by this plugin. When present, host candidate
    // updates are delivered to this Page and it is treated as an input-method
    // surface for focus routing.
    ovl_id page;
} ovl_input_method_registration_request;

typedef struct ovl_clipboard_history_request {
    uint32_t size;
    uint32_t version;
    uint32_t max_items;
} ovl_clipboard_history_request;

typedef struct ovl_clipboard_history_response {
    uint32_t size;
    uint32_t version;
    // Host-owned JSON. Release with host->free_string after consuming it;
    // the buffer remains valid until released and is not NUL-terminated.
    ovl_string items_json;
} ovl_clipboard_history_response;

typedef struct ovl_clipboard_item_request {
    uint32_t size;
    uint32_t version;
    ovl_string item_id;
} ovl_clipboard_item_request;

typedef struct ovl_page_create_request {
    uint32_t size;
    uint32_t version;
    ovl_string url;
    uint32_t width;
    uint32_t height;
    ovl_id parent_node;
    float x;
    float y;
    float z;
    float scale_x;
    float scale_y;
    float opacity;
    // Optional tail. A background page has a browser and Surface, but no
    // Node/View until its UI is requested. It remains loaded while hidden.
    uint32_t flags;
} ovl_page_create_request;

#define OVL_PAGE_BACKGROUND 1u
// Opt in to the layer above focused Views under orthographic cameras.
#define OVL_PAGE_TOPMOST 2u

typedef struct ovl_page_create_response {
    uint32_t size;
    uint32_t version;
    ovl_id page;
    ovl_id surface;
    ovl_id node;
    ovl_id view;
    // Output selected by the host for pages that are immediately interactive.
    // Appended so older plugins keep the original response layout.
    ovl_id output;
} ovl_page_create_response;

typedef struct ovl_page_destroy_request {
    uint32_t size;
    uint32_t version;
    ovl_id page;
    ovl_id surface;
    ovl_id node;
    ovl_id view;
} ovl_page_destroy_request;

typedef struct ovl_page_resize_request {
    uint32_t size;
    uint32_t version;
    ovl_id page;
    uint32_t width;
    uint32_t height;
} ovl_page_resize_request;

typedef struct ovl_page_navigate_request {
    uint32_t size;
    uint32_t version;
    ovl_id page;
    ovl_string url;
} ovl_page_navigate_request;

typedef struct ovl_transform {
    float matrix[16];
} ovl_transform;

typedef struct ovl_node_create_request {
    uint32_t size;
    uint32_t version;
    ovl_id parent;
    ovl_string name;
} ovl_node_create_request;

typedef struct ovl_node_create_response {
    uint32_t size;
    uint32_t version;
    ovl_id node;
} ovl_node_create_response;

typedef struct ovl_node_update_request {
    uint32_t size;
    uint32_t version;
    ovl_id node;
    ovl_id parent;
    uint32_t parent_set;
    ovl_transform transform;
    int32_t order;
    uint32_t visible;
} ovl_node_update_request;

typedef struct ovl_view_update_request {
    uint32_t size;
    uint32_t version;
    ovl_id view;
    float opacity;
    uint32_t interactive;
    uint32_t visible;
} ovl_view_update_request;

typedef struct ovl_entity_request {
    uint32_t size;
    uint32_t version;
    ovl_id entity;
} ovl_entity_request;

struct ovl_host_api {
    uint32_t size;
    uint32_t version;
    void* host_user;

    ovl_result (OVL_ABI_CALL* register_command)(
        const ovl_host_api* api,
        const ovl_command_description* description,
        ovl_command_handler_fn handler,
        void* plugin_state,
        ovl_plugin_registration* registration);
    ovl_result (OVL_ABI_CALL* unregister)(
        const ovl_host_api* api,
        ovl_plugin_registration registration);
    ovl_result (OVL_ABI_CALL* emit_event)(
        const ovl_host_api* api,
        ovl_string event_name,
        ovl_string payload_json);
    // Control commands execute on the host thread. Worker calls wait and are
    // canceled with OVL_BUSY when the plugin stops. Host-thread callbacks must
    // not join workers that are waiting for host commands. Error messages are
    // borrowed until the next API call on the calling thread; copy if retained.
    ovl_result (OVL_ABI_CALL* query_json)(
        const ovl_host_api* api,
        ovl_string query_name,
        ovl_string arguments_json,
        ovl_string* result_json);
    void (OVL_ABI_CALL* free_string)(
        const ovl_host_api* api,
        ovl_string value);
    // Appended to preserve the offsets of the original ABI fields.
    ovl_result (OVL_ABI_CALL* create_page)(
        const ovl_host_api* api,
        const ovl_page_create_request* request,
        ovl_page_create_response* response);
    ovl_result (OVL_ABI_CALL* destroy_page)(
        const ovl_host_api* api,
        const ovl_page_destroy_request* request);
    ovl_result (OVL_ABI_CALL* create_node)(
        const ovl_host_api* api,
        const ovl_node_create_request* request,
        ovl_node_create_response* response);
    ovl_result (OVL_ABI_CALL* update_node)(
        const ovl_host_api* api,
        const ovl_node_update_request* request);
    ovl_result (OVL_ABI_CALL* update_view)(
        const ovl_host_api* api,
        const ovl_view_update_request* request);
    ovl_result (OVL_ABI_CALL* destroy_entity)(
        const ovl_host_api* api,
        const ovl_entity_request* request);
    // Appended fields are optional and must be gated with host_api.size by plugins.
    ovl_result (OVL_ABI_CALL* register_input)(
        const ovl_host_api* api,
        const ovl_input_subscription_request* request,
        ovl_plugin_registration* registration);
    ovl_result (OVL_ABI_CALL* register_hotkey)(
        const ovl_host_api* api,
        const ovl_hotkey_registration_request* request,
        ovl_plugin_registration* registration);
    ovl_result (OVL_ABI_CALL* set_input_focus)(
        const ovl_host_api* api,
        const ovl_input_focus_request* request);
    ovl_result (OVL_ABI_CALL* resize_page)(
        const ovl_host_api* api,
        const ovl_page_resize_request* request);
    ovl_result (OVL_ABI_CALL* navigate_page)(
        const ovl_host_api* api,
        const ovl_page_navigate_request* request);
    // Input method and clipboard APIs are appended for ABI compatibility.
    ovl_result (OVL_ABI_CALL* register_input_method)(
        const ovl_host_api* api,
        const ovl_input_method_registration_request* request,
        ovl_plugin_registration* registration);
    ovl_result (OVL_ABI_CALL* commit_text)(
        const ovl_host_api* api,
        const ovl_input_text_request* request);
    ovl_result (OVL_ABI_CALL* update_composition)(
        const ovl_host_api* api,
        const ovl_input_composition_request* request);
    ovl_result (OVL_ABI_CALL* update_candidates)(
        const ovl_host_api* api,
        const ovl_input_candidate_request* request);
    ovl_result (OVL_ABI_CALL* read_clipboard_history)(
        const ovl_host_api* api,
        const ovl_clipboard_history_request* request,
        ovl_clipboard_history_response* response);
    ovl_result (OVL_ABI_CALL* paste_clipboard_item)(
        const ovl_host_api* api,
        const ovl_clipboard_item_request* request);
    ovl_result (OVL_ABI_CALL* delete_clipboard_item)(
        const ovl_host_api* api,
        const ovl_clipboard_item_request* request);
    ovl_result (OVL_ABI_CALL* post_page_message)(
        const ovl_host_api* api,
        ovl_id page,
        ovl_string message);
};

struct ovl_plugin_context {
    uint32_t size;
    uint32_t version;
    ovl_string plugin_id;
    ovl_string plugin_version;
    ovl_string package_root;
    ovl_string data_root;
    ovl_string cache_root;
    const ovl_host_api* host;
};

typedef ovl_result (OVL_ABI_CALL* ovl_plugin_entry_fn)(
    const ovl_plugin_context* context,
    void** plugin_state,
    ovl_plugin_stop_fn* stop);

typedef struct ovl_plugin_descriptor {
    uint32_t size;
    uint32_t abi_version;
    ovl_string id;
    ovl_string version;
    ovl_string entry_symbol;
} ovl_plugin_descriptor;
