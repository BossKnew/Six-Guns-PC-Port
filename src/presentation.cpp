#include "presentation.hpp"

namespace sg {
void Presentation::setLabel(u64 id,string_view text) {
    if(text.empty()) labels.erase(id);
    else labels.insert_or_assign(id,string(text));
}

string_view Presentation::label(u64 id) const {
    auto it=labels.find(id);
    return it==labels.end()?string_view{}:string_view(it->second);
}

void Presentation::toast(string_view text) {
    notification=string(text);
}

}
