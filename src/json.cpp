#include "android.hpp"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <cmath>

namespace sg {
namespace {
struct Apartment {
    Apartment() {winrt::init_apartment();}
    ~Apartment() {winrt::uninit_apartment();}
};
}
u64 Android::jsonCall(const string& sig,const Words& args) {
    using namespace winrt::Windows::Data::Json;
    const auto id=args.at(0);
    if(sig.starts_with("java/util/Iterator.")) {
        auto& [owner,at]=keyIterators.at(id);
        auto& names=jsonMaps.at(owner).keys;
        if(sig=="java/util/Iterator.hasNext()Z") return at<names.size();
        if(sig=="java/util/Iterator.next()Ljava/lang/Object;") return newRef({"java/lang/String",names.at(at++)});
        throw Unsupported("JSON iterator "+sig);
    }
    require(object(id).kind=="org/json/JSONObject","expected JSONObject");
    if(sig=="org/json/JSONObject.<init>(Ljava/lang/String;)V") {
        static thread_local Apartment apartment;
        const auto& input=object(args.at(1)).value;
        require(input.size()<=4ull<<20,"JSON size limit");
        std::function<void(u64,const JsonObject&,unsigned)> parse;
        parse=[&](u64 dest,const JsonObject& obj,unsigned depth) {
            require(depth<16 && obj.Size()<=65536,"JSON object limit");
            auto& result=jsonMaps[dest];
            for(const auto& entry:obj) {
                const auto value=entry.Value();
                auto key=winrt::to_string(entry.Key());
                u64 ref=0;
                switch(value.ValueType()) {
                case JsonValueType::String:
                    ref=newRef({"java/lang/String",winrt::to_string(value.GetString())});
                    break;
                case JsonValueType::Number:{
                    double number=value.GetNumber();
                    require(std::abs(number)<9007199254740992.0 && std::trunc(number)==number,"unsupported JSON number");
                    ref=newRef({"java/lang/Long",std::to_string(std::int64_t(number))});
                    break;
                }
                case JsonValueType::Object:
                    ref=newRef({"org/json/JSONObject",""});
                    parse(ref,value.GetObject(),depth+1);
                    break;
                default:throw Unsupported("JSON value type");
                }
                result.keys.push_back(key);
                require(result.values.emplace(std::move(key),ref).second,"duplicate JSON key");
            }
        };
        parse(id,JsonObject::Parse(winrt::to_hstring(input)),0);
        return 0;
    }
    auto& dict=jsonMaps.at(id);
    if(sig=="org/json/JSONObject.keys()Ljava/util/Iterator;") {
        auto iter=newRef({"java/util/Iterator",""});
        keyIterators[iter]={id,0};
        std::cout<<"JSON iterating keys="<<dict.keys.size()<<"\n";
        return iter;
    }
    const auto& name=object(args.at(1)).value;
    auto it=dict.values.find(name);
    if(sig=="org/json/JSONObject.has(Ljava/lang/String;)Z") return it!=dict.values.end();
    if(sig=="org/json/JSONObject.optString(Ljava/lang/String;)Ljava/lang/String;" && it==dict.values.end())
        return newRef({"java/lang/String",""});
    require(it!=dict.values.end(),"missing JSON key");
    const auto ref=it->second;
    auto& data=object(ref);
    if(sig=="org/json/JSONObject.get(Ljava/lang/String;)Ljava/lang/Object;") return ref;
    if(sig=="org/json/JSONObject.getJSONObject(Ljava/lang/String;)Lorg/json/JSONObject;" && data.kind=="org/json/JSONObject")
        return ref;
    if((sig=="org/json/JSONObject.getString(Ljava/lang/String;)Ljava/lang/String;" ||
        sig=="org/json/JSONObject.optString(Ljava/lang/String;)Ljava/lang/String;") && data.kind=="java/lang/String")
        return ref;
    if(data.kind=="java/lang/Long") {
        if(sig=="org/json/JSONObject.getInt(Ljava/lang/String;)I") return u32(std::stoi(data.value));
        if(sig=="org/json/JSONObject.getLong(Ljava/lang/String;)J") return u64(std::stoll(data.value));
    }
    throw Unsupported("JSON access "+sig);
}
}
