#include <overlay/single_instance.h>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace overlay::platform {

SingleInstance::SingleInstance(std::wstring name) : name_(std::move(name)) {}

SingleInstance::~SingleInstance() {
#if defined(_WIN32)
    if (mutex_) CloseHandle(static_cast<HANDLE>(mutex_));
#endif
}

bool SingleInstance::acquire() {
#if defined(_WIN32)
    mutex_ = CreateMutexW(nullptr, TRUE, name_.c_str());
    if (!mutex_) return false;
    owned_ = GetLastError() != ERROR_ALREADY_EXISTS;
    return owned_;
#else
    owned_ = true;
    return true;
#endif
}

}

