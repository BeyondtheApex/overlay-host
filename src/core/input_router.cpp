#include <overlay/input_router.h>

#include <algorithm>

namespace overlay {

namespace {
constexpr uint32_t kVkShift = 0x10;
constexpr uint32_t kVkControl = 0x11;
constexpr uint32_t kVkMenu = 0x12;
constexpr uint32_t kVkLShift = 0xa0;
constexpr uint32_t kVkRShift = 0xa1;
constexpr uint32_t kVkLControl = 0xa2;
constexpr uint32_t kVkRControl = 0xa3;
constexpr uint32_t kVkLMenu = 0xa4;
constexpr uint32_t kVkRMenu = 0xa5;
constexpr uint32_t kVkLwin = 0x5b;
constexpr uint32_t kVkRwin = 0x5c;
}

uint32_t physical_keyboard_key(uint32_t virtual_key, uint32_t scan_code) {
    if (virtual_key == kVkShift && (scan_code & 0xffu))
        return (scan_code & 0xffu) == 0x36u ? kVkRShift : kVkLShift;
    if (virtual_key == kVkControl && (scan_code & 0xffu))
        return (scan_code & 0xff00u) == 0xe000u ? kVkRControl : kVkLControl;
    if (virtual_key == kVkMenu && (scan_code & 0xffu))
        return (scan_code & 0xff00u) == 0xe000u ? kVkRMenu : kVkLMenu;
    return virtual_key;
}

InputRouter::RegistrationId InputRouter::subscribe(uint32_t kind_mask, int32_t priority, bool consume, Handler handler) {
    if (!kind_mask || !handler) return 0;
    std::lock_guard lock(mutex_);
    const RegistrationId id = next_id_++;
    registrations_.emplace(id, Registration{id, kind_mask, 0, 0, priority, consume, false, std::move(handler)});
    return id;
}

InputRouter::RegistrationId InputRouter::register_hotkey(uint32_t virtual_key, uint32_t modifiers,
                                                         int32_t priority, bool consume, Handler handler) {
    if (!virtual_key || !handler) return 0;
    std::lock_guard lock(mutex_);
    for (const auto& [id, registration] : registrations_) {
        (void)id;
        if (registration.hotkey && registration.virtual_key == virtual_key && registration.modifiers == modifiers &&
            registration.priority == priority) return 0;
    }
    const RegistrationId id = next_id_++;
    registrations_.emplace(id, Registration{id, input_kind_mask(RoutedInputKind::Keyboard), virtual_key,
        modifiers, priority, consume, true, std::move(handler)});
    return id;
}

bool InputRouter::has_hotkey_conflict(uint32_t virtual_key, uint32_t modifiers, int32_t priority) const {
    std::lock_guard lock(mutex_);
    return std::any_of(registrations_.begin(), registrations_.end(), [&](const auto& item) {
        const Registration& registration = item.second;
        return registration.hotkey && registration.virtual_key == virtual_key &&
            registration.modifiers == modifiers && registration.priority == priority;
    });
}

bool InputRouter::unregister(RegistrationId id) {
    std::lock_guard lock(mutex_);
    return registrations_.erase(id) != 0;
}

uint32_t InputRouter::modifiers_locked() const {
    uint32_t modifiers = 0;
    if (pressed_keys_.contains(kVkShift) || pressed_keys_.contains(kVkLShift) || pressed_keys_.contains(kVkRShift))
        modifiers |= InputModifierShift;
    if (pressed_keys_.contains(kVkControl) || pressed_keys_.contains(kVkLControl) || pressed_keys_.contains(kVkRControl))
        modifiers |= InputModifierControl;
    if (pressed_keys_.contains(kVkMenu) || pressed_keys_.contains(kVkLMenu) || pressed_keys_.contains(kVkRMenu))
        modifiers |= InputModifierAlt;
    if (pressed_keys_.contains(kVkLwin) || pressed_keys_.contains(kVkRwin)) modifiers |= InputModifierMeta;
    return modifiers;
}

void InputRouter::update_keyboard_locked(RoutedInputEvent& event) {
    const auto key = physical_keyboard_key(event.code, static_cast<uint32_t>(event.value_x));
    if (event.pressed && pressed_keys_.contains(key)) event.flags |= OVL_INPUT_FLAG_REPEAT;
    if (event.pressed) pressed_keys_.insert(key);
    else pressed_keys_.erase(key);
    event.modifiers = modifiers_locked();
}

void InputRouter::set_hotkey_handler(Handler handler) {
    std::lock_guard lock(mutex_);
    hotkey_handler_ = std::move(handler);
}

void InputRouter::observe_keyboard(RoutedInputEvent event) {
    if (event.kind != RoutedInputKind::Keyboard) return;
    std::lock_guard lock(mutex_);
    update_keyboard_locked(event);
}

InputDispatchResult InputRouter::dispatch(RoutedInputEvent event) {
    std::vector<Registration> matches;
    InputDispatchResult result;
    Handler host_hotkey;
    {
        std::lock_guard lock(mutex_);
        if (event.kind == RoutedInputKind::Keyboard && !(event.flags & InputFlagObserved))
            update_keyboard_locked(event);
        if (event.flags & (InputFlagCaptured | InputFlagObserved))
            event.modifiers = static_cast<uint32_t>(event.value_y);
        host_hotkey = hotkey_handler_;
        const uint32_t mask = input_kind_mask(event.kind);
        for (const auto& [id, registration] : registrations_) {
            if (event.flags & InputFlagObserved) break;
            (void)id;
            if (!(registration.kind_mask & mask)) continue;
            if (registration.hotkey && (!event.pressed || event.code != registration.virtual_key ||
                                       event.modifiers != registration.modifiers)) continue;
            matches.push_back(registration);
        }
    }
    if (event.kind == RoutedInputKind::Keyboard && host_hotkey && host_hotkey(event)) {
        result.consumed = true;
        return result;
    }
    if (event.flags & InputFlagObserved) return result;
    std::sort(matches.begin(), matches.end(), [](const Registration& left, const Registration& right) {
        if (left.priority != right.priority) return left.priority > right.priority;
        return left.id < right.id;
    });
    for (const Registration& registration : matches) {
        const bool handled = registration.handler(event);
        if (handled && registration.consume) {
            result.consumed = true;
            break;
        }
    }
    return result;
}

uint32_t InputRouter::current_modifiers() const {
    std::lock_guard lock(mutex_);
    return modifiers_locked();
}

size_t InputRouter::registration_count() const {
    std::lock_guard lock(mutex_);
    return registrations_.size();
}

} // namespace overlay
