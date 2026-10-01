#pragma once

#include <overlay/abi.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace overlay {

enum class InputDomain : uint32_t { NativeWindow, DesktopOverlay };

struct InputTarget {
    ovl_id output{};
    ovl_id view{};
    ovl_id page{};
    InputDomain domain{InputDomain::DesktopOverlay};

    bool valid() const { return page != 0 && view != 0 && output != 0; }
    bool operator==(const InputTarget&) const = default;
};

struct FocusSnapshot {
    std::optional<InputTarget> native;
    std::optional<InputTarget> overlay;
    std::optional<InputTarget> active;
    uint64_t generation{};
};

// Separates Windows HWND focus from the logical focus used by non-activating
// desktop overlay Views. Only active() owns CEF's browser focus.
class FocusController final {
public:
    using Transition = std::function<void(std::optional<InputTarget>, std::optional<InputTarget>)>;

    void set_transition_handler(Transition handler);
    void activate_native(InputTarget target);
    void activate_overlay(InputTarget target);
    void clear_overlay();
    void native_window_lost_focus(ovl_id output);
    void remove_page(ovl_id page);
    void set_page_text_focus(ovl_id page, bool focused);

    bool is_native_active(ovl_id output, ovl_id page) const;
    bool page_text_focused(ovl_id page) const;
    FocusSnapshot snapshot() const;

private:
    std::optional<InputTarget> effective_locked() const;
    void transition(std::optional<InputTarget> previous, std::optional<InputTarget> next);

    mutable std::mutex mutex_;
    std::optional<InputTarget> native_;
    std::optional<InputTarget> overlay_;
    std::unordered_map<ovl_id, bool> page_text_focus_;
    Transition transition_handler_;
    uint64_t generation_{};
};

} // namespace overlay
