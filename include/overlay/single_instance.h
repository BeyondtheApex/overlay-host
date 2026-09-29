#pragma once

#include <string>

namespace overlay::platform {

class SingleInstance final {
public:
    explicit SingleInstance(std::wstring name);
    ~SingleInstance();

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool acquire();
    bool owned() const { return owned_; }

private:
    std::wstring name_;
    void* mutex_{nullptr};
    bool owned_{false};
};

}

