#pragma once

#include <overlay/abi.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace overlay {

enum class RoutedInputKind : uint32_t { MouseMove = 1, MouseButton = 2, MouseWheel = 3, Keyboard = 4, Text = 5, ImeComposition = 6 };

// This type deliberately contains no Win32/CEF types. Platform code translates
// native messages at the boundary before they enter the shared router.
struct RoutedInputEvent {
    RoutedInputKind kind{};
    uint32_t flags{};
    uint32_t code{};
    int32_t value_x{};
    int32_t value_y{};
    uint64_t timestamp{};
    uint32_t modifiers{};
    bool pressed{};
    // Logical destination selected by FocusController. Zero means that the
    // event has not crossed the host routing boundary yet.
    ovl_id output{};
    ovl_id view{};
    ovl_id page{};
    uint32_t domain{};
    std::string text;
};

// Keep the generic virtual key in RoutedInputEvent for text/IME consumers.
// Shortcut matching and pressed-key ownership use the physical modifier side.
uint32_t physical_keyboard_key(uint32_t virtual_key, uint32_t scan_code);

enum InputModifier : uint32_t {
    InputModifierShift = 1u << 0,
    InputModifierControl = 1u << 1,
    InputModifierAlt = 1u << 2,
    InputModifierMeta = 1u << 3,
};

// Host-only origin flag: captured keys have no WM_KEY or Raw Input duplicate.
inline constexpr uint32_t InputFlagCaptured = 1u << 20;
// A forwarded modifier observed on the hook queue, for ordered hold releases.
inline constexpr uint32_t InputFlagObserved = 1u << 21;
inline constexpr uint32_t InputFlagUnorderedModifiers = 1u << 22;

struct InputDispatchResult {
    bool consumed{}; // Host routing only; Win32 capture decides system suppression before dispatch.
};

class InputRouter final {
public:
    using RegistrationId = uint64_t;
    using Handler = std::function<bool(const RoutedInputEvent&)>;

    RegistrationId subscribe(uint32_t kind_mask, int32_t priority, bool consume, Handler handler);
    RegistrationId register_hotkey(uint32_t virtual_key, uint32_t modifiers, int32_t priority,
                                  bool consume, Handler handler);
    void set_hotkey_handler(Handler handler);
    bool has_hotkey_conflict(uint32_t virtual_key, uint32_t modifiers, int32_t priority) const;
    bool unregister(RegistrationId id);
    InputDispatchResult dispatch(RoutedInputEvent event);
    // Reconcile native/raw copies and captured releases without firing handlers.
    void observe_keyboard(RoutedInputEvent event);
    uint32_t current_modifiers() const;
    size_t registration_count() const;

private:
    struct Registration {
        RegistrationId id{};
        uint32_t kind_mask{};
        uint32_t virtual_key{};
        uint32_t modifiers{};
        int32_t priority{};
        bool consume{};
        bool hotkey{};
        Handler handler;
    };

    uint32_t modifiers_locked() const;
    void update_keyboard_locked(RoutedInputEvent& event);
    mutable std::mutex mutex_;
    RegistrationId next_id_{1};
    std::unordered_set<uint32_t> pressed_keys_;
    std::unordered_map<RegistrationId, Registration> registrations_;
    Handler hotkey_handler_;
};

constexpr uint32_t input_kind_mask(RoutedInputKind kind) {
    return 1u << (static_cast<uint32_t>(kind) - 1u);
}

} // namespace overlay
