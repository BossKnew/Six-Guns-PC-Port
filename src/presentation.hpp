#pragma once
#include "base.hpp"

namespace sg {
// Store the original message and label bytes supplied by the guest.
class Presentation {
    std::map<u64,string> labels;
    std::optional<string> notification;
public:
    void setLabel(u64 id,string_view text);
    void toast(string_view text);
    const auto& message() const {return notification;}
    string_view label(u64 id) const;
};
}
