#include <overlay/focus_controller.h>

namespace overlay {

void FocusController::set_transition_handler(Transition handler) {
    std::lock_guard lock(mutex_);
    transition_handler_ = std::move(handler);
}

std::optional<InputTarget> FocusController::effective_locked() const {
    if (overlay_) return overlay_;
    return native_;
}

void FocusController::transition(std::optional<InputTarget> previous, std::optional<InputTarget> next) {
    Transition handler;
    {
        std::lock_guard lock(mutex_);
        handler = transition_handler_;
    }
    if (handler && previous != next) handler(std::move(previous), std::move(next));
}

void FocusController::activate_native(InputTarget target) {
    if (!target.valid() || target.domain != InputDomain::NativeWindow) return;
    std::optional<InputTarget> previous;
    std::optional<InputTarget> next;
    {
        std::lock_guard lock(mutex_);
        previous = effective_locked();
        if (overlay_) page_text_focus_[overlay_->page] = false;
        native_ = target;
        overlay_.reset();
        next = effective_locked();
        if (previous != next) ++generation_;
    }
    transition(std::move(previous), std::move(next));
}

void FocusController::activate_overlay(InputTarget target) {
    if (!target.valid() || target.domain != InputDomain::DesktopOverlay) return;
    std::optional<InputTarget> previous;
    std::optional<InputTarget> next;
    {
        std::lock_guard lock(mutex_);
        previous = effective_locked();
        if (overlay_ && overlay_->page != target.page) page_text_focus_[overlay_->page] = false;
        if (native_ && native_->page != target.page) page_text_focus_[native_->page] = false;
        overlay_ = target;
        next = effective_locked();
        if (previous != next) ++generation_;
    }
    transition(std::move(previous), std::move(next));
}

void FocusController::clear_overlay() {
    std::optional<InputTarget> previous;
    std::optional<InputTarget> next;
    {
        std::lock_guard lock(mutex_);
        if (!overlay_) return;
        previous = effective_locked();
        page_text_focus_[overlay_->page] = false;
        overlay_.reset();
        next = effective_locked();
        if (previous != next) ++generation_;
    }
    transition(std::move(previous), std::move(next));
}

void FocusController::native_window_lost_focus(ovl_id output) {
    std::optional<InputTarget> previous;
    std::optional<InputTarget> next;
    {
        std::lock_guard lock(mutex_);
        if (!native_ || native_->output != output) return;
        previous = effective_locked();
        native_.reset();
        next = effective_locked();
        if (previous != next) ++generation_;
    }
    transition(std::move(previous), std::move(next));
}

void FocusController::remove_page(ovl_id page) {
    std::optional<InputTarget> previous;
    std::optional<InputTarget> next;
    {
        std::lock_guard lock(mutex_);
        previous = effective_locked();
        if (native_ && native_->page == page) native_.reset();
        if (overlay_ && overlay_->page == page) overlay_.reset();
        page_text_focus_.erase(page);
        next = effective_locked();
        if (previous != next) ++generation_;
    }
    transition(std::move(previous), std::move(next));
}

void FocusController::set_page_text_focus(ovl_id page, bool focused) {
    std::lock_guard lock(mutex_);
    if (page) page_text_focus_[page] = focused;
}

bool FocusController::is_native_active(ovl_id output, ovl_id page) const {
    std::lock_guard lock(mutex_);
    return !overlay_ && native_ && native_->output == output && native_->page == page;
}

bool FocusController::page_text_focused(ovl_id page) const {
    std::lock_guard lock(mutex_);
    return page_text_focus_.contains(page) && page_text_focus_.at(page);
}

FocusSnapshot FocusController::snapshot() const {
    std::lock_guard lock(mutex_);
    return {native_, overlay_, effective_locked(), generation_};
}

} // namespace overlay
