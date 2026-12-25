// Translation of the GLSL ES subset used by the external 29923 materials.
// Preprocess the actual guest macros, including DU_inMeshLod, before parsing.
// No shader includes, disk access or lookup by file name.
namespace glsl {
using namespace std::literals;
static thread_local bool preparing=false;
struct Field {
    string name,type;
    u32 count=1;
    bool operator==(const Field&) const=default;
    u32 width() const {
        if(type=="mat4") return 16;
        if(type=="float" || type=="int" || type=="sampler2D") return 1;
        if(type=="vec2" || type=="vec3" || type=="vec4") return type[3]-'0';
        throw Unsupported("GLSL field type "+type);
    }
    string hlsl() const {
        if(type=="mat4") return "column_major float4x4";
        if(type.starts_with("vec")) return "float"+type.substr(3);
        return type;
    }
};
struct Stage {
    u32 type=0;
    bool removed=false;
    string source;
    ComPtr<ID3DBlob> bytecode;
    std::vector<Field> inputs,outputs,uniforms;
    std::map<string,u32> active,attributes,samplers;
    u32 bufferSize=0;
    void compile(const std::vector<Field>* layout=nullptr,const std::set<string>* used=nullptr);
};
static string logText(ID3DBlob* msg) {
    if(!msg) return "unspecified compiler error";
    string text(static_cast<char*>(msg->GetBufferPointer()),msg->GetBufferSize());
    std::replace(text.begin(),text.end(),'\n',' ');
    std::erase(text,'\r');std::erase(text,'\0');
    return text.substr(0,650);
}
static bool alpha(char c) {
    return (c>='A' && c<='Z') || (c>='a' && c<='z') || c=='_';
}
static bool digit(char c) {return c>='0' && c<='9';}

using Tokens=std::vector<string>;
static Tokens preprocess(string_view source) {
    require(!source.empty() && source.size()<=262144,"invalid GLSL input size");
    ComPtr<ID3DBlob> result,errors;
    if(FAILED(D3DPreprocess(source.data(),source.size(),"guest",nullptr,nullptr,&result,&errors)))
        throw Unsupported("GLSL directives "+logText(errors.Get()));
    require(result->GetBufferSize()<=1048576,"GLSL expansion limit");
    string_view text(static_cast<char*>(result->GetBufferPointer()),result->GetBufferSize());
    Tokens tokens;
    for(size_t i=0;i<text.size();) {
        auto first=text[i];
        if(first=='#') { // compiler line numbers
            require(text.substr(i).starts_with("#line"),"unexpected preprocessor directive");
            i=text.find('\n',i);
            continue;
        }
        if(first<=32) {++i;continue;}
        const auto begin=i++;
        if(alpha(first)) {
            while(i<text.size() && (alpha(text[i]) || digit(text[i]))) ++i;
        } else if(digit(first) || (first=='.' && i<text.size() && digit(text[i]))) {
            while(i<text.size() && (digit(text[i]) || text[i]=='.')) ++i;
            if(i<text.size() && (text[i]=='e' || text[i]=='E')) {
                ++i;
                if(i<text.size() && (text[i]=='-' || text[i]=='+')) ++i;
                while(i<text.size() && digit(text[i])) ++i;
            }
            if(i<text.size() && text[i]=='f') ++i;
        } else {
            if("()[]{};,.+-*/!<>=&|"sv.find(first)==string_view::npos) throw Unsupported("GLSL token");
            if(i<text.size() && ((text[i]=='=' && "+-*/!<>="sv.find(first)!=string_view::npos) ||
               (first==text[i] && "&|+-"sv.find(first)!=string_view::npos))) ++i;
        }
        auto item=text.substr(begin,i-begin);
        if(item=="highp" || item=="mediump" || item=="lowp") continue;
        tokens.emplace_back(item);
    }
    return tokens;
}

// Five shipped pixel sources contain invalid expressions even after macro expansion.
// Restrict repairs to the exact token streams. Never guess for an unfamiliar shader.
static void repairMaterial(Tokens& tokens) {
    string normalized;
    for(const auto& t:tokens) {
        if(!normalized.empty()) normalized+=' ';
        normalized+=t;
    }
    const auto key=sha256({reinterpret_cast<const u8*>(normalized.data()),normalized.size()});
    auto replace=[&](const Tokens& from,const Tokens& to) {
        auto p=std::ranges::search(tokens,from);
        require(!p.empty(),"unexpected material repair site");
        auto at=tokens.erase(p.begin(),p.end());
        tokens.insert(at,to.begin(),to.end());
    };
    string_view label;
    if(key=="f12e4723faf6a96a4ed13953003f49dabc3f1e66c0d94167bae028dfcbb0bf6b") {
        label="diffuse_basicblends";
        // diffuse is vec3. Preserve the original sampled alpha.
        replace({"diffuse",".","a"},{"texture2D","(","diffuseMap",",","uv",")",".","a"});
    } else if(key=="8314cf7283b36e9f895625c941964e9fc6eb95375f606544373cd1458780f8e0") {
        label="dyn_diffuse";
        replace({"mix","(","(","DFcol"},{"mix","(","DFcol"});
    } else if(key=="d5775d255feba79bb5dbb15a11c07d52ce0efca309823e11ef7fb7a7536b8427") {
        label="fx_diffuse_colored_alpha";
        // The XML and vertex source declare these, but the fragment source omits both.
        tokens.insert(tokens.begin(),{"uniform","vec3","Gamma",";","uniform","vec3","Luminance",";"});
    } else if(key=="5a6c001c5163a7ab42c4e2553e7e4a8047571751a8d6969831af9052bc7aee24") {
        label="fx_ndis_bump_moving_vcalpha";
        // GLSL consumes only the first remaining constructor component.
        replace({",","VCAlpha",")"},{",","VCAlpha",".","x",")"});
    } else if(key=="2e62ef221d4e43dd541d71f5a7e5558a9b20823979015f3cd61144cc76a23b36") {
        label="fx_water";
        // The result was vec3. Keep the original water diffuse alpha.
        replace({"vec4","Col","=","Complete",";"},{"vec4","Col","=","vec4","(","Complete",",","diffuseCol",".","a",")",";"});
    } else return;
    if(!preparing) std::cout<<"GLSL repair="<<label<<'\n';
}

struct Parser {
    Tokens tokens;
    std::map<string,Field> variables;
    std::vector<Field> parameters,attributes,varyings;
    Parser(string_view source,bool vs) {
        auto full=preprocess(source);
        if(!vs) repairMaterial(full);
        for(size_t i=0;i<full.size();) {
            const auto& storage=full[i++];
            if(storage!="attribute" && storage!="varying" && storage!="uniform") {
                tokens.push_back(storage);
                continue;
            }
            require(i+2<full.size(),"incomplete field");
            Field f{full[i+1],full[i]};
            i+=2;
            require(alpha(f.name[0]) && f.name.size()<256,"invalid GLSL identifier");
            if(full.at(i)=="[") {
                require(i+3<full.size() && full[i+2]=="]","array declaration");
                f.count=0;
                for(char c:full[i+1]) {
                    require(digit(c) && f.count<64,"array size");
                    f.count=f.count*10+c-'0';
                }
                require(f.count && f.count<=64 && storage=="uniform","invalid uniform array");
                i+=3;
            }
            require(full.at(i++)==";" && variables.emplace(f.name,f).second,"invalid or duplicate field");
            f.width();
            if(storage=="uniform") parameters.push_back(f);
            else if(storage=="attribute") attributes.push_back(f);
            else varyings.push_back(f);
        }
        std::ranges::sort(varyings,{},&Field::name);
        require(attributes.size()<=16 && varyings.size()<=16 && parameters.size()<=128,"GLSL field limits");
    }

    // Convert one expression/function body. Constructors with a single scalar
    // broadcast to all components. GLSL matrix products use mul, not elementwise *.
    string translate(size_t& pos,unsigned depth=0) const {
        require(depth<=64,"GLSL nesting");
        string out;
        static const std::map<string,string,std::less<>> builtins={
            {"vec2","float2"},{"vec3","float3"},{"vec4","float4"},{"mix","lerp"},{"fract","frac"}};
        static const std::set<string,std::less<>> keywords={
            "float","int","bool","if","else","void","return","const","true","false","normalize","dot",
            "cross","clamp","min","max","pow","cos","sin","abs","step"};
        unsigned braces=0;
        while(pos<tokens.size()) {
            const auto& t=tokens[pos++];
            if(!depth) {
                if(t=="{") ++braces;
                if(t=="}") {require(braces>0,"unmatched GLSL brace");--braces;}
                // A GLSL global const is a literal, never an HLSL $Globals input.
                if(!braces && t=="const") out+="static ";
            }
            if(t==")") {
                require(depth>0,"unpaired GLSL closing parenthesis");
                return out;
            }
            if(t=="(") {
                const auto body=translate(pos,depth+1);
                out+="( "+body+") ";
            } else if(t=="texture2D") {
                require(tokens.at(pos++)=="(","texture call");
                auto key=tokens.at(pos++);
                require(variables.contains(key) && variables.at(key).type=="sampler2D" && tokens.at(pos++)==",",
                        "texture argument");
                auto uv=translate(pos,depth+1);
                out+="tex_"+key+".Sample(smp_"+key+", "+uv+") ";
            } else if(variables.contains(t) && variables.at(t).type=="mat4" &&
                      pos<tokens.size() && tokens[pos]=="*") {
                ++pos;
                require(tokens.at(pos++)=="vec4" && tokens.at(pos++)=="(","matrix product shape");
                auto value=translate(pos,depth+1);
                out+="mul(g_"+t+",float4("+value+")) ";
            } else if((t=="vec2" || t=="vec3" || t=="vec4") && tokens.at(pos)=="(") {
                ++pos;
                auto body=translate(pos,depth+1);
                unsigned level=0;
                bool multiple=false;
                for(char c:body) {
                    if(c=='(') ++level;
                    if(c==')') --level;
                    if(c==',' && !level) multiple=true;
                }
                const auto& type=builtins.at(t);
                out+=(multiple?type:"("+type+")")+"("+body+") ";
            } else if(!alpha(t.front()) || (pos>=2 && tokens[pos-2]==".") || keywords.contains(t)) out+=t+" ";
            else if(builtins.contains(t)) out+=builtins.at(t)+" ";
            else out+="g_"+t+" ";
        }
        require(!braces && !depth,"unfinished GLSL scope");
        return out;
    }

    string hlsl(bool vs,const std::vector<Field>& layout,const std::set<string>* used) const {
        string cb,source;
        unsigned texture=0;
        for(const auto& f:parameters) {
            if(f.type=="sampler2D") {
                require(!vs && f.count==1 && texture<16,"unsupported sampler layout");
                source+=format("Texture2D tex_{}:register(t{});SamplerState smp_{}:register(s{});\n",
                               f.name,texture,f.name,texture);
                ++texture;
            } else {
                cb+=f.hlsl()+" g_"+f.name+(f.count>1?format("[{}]",f.count):"")+";\n";
            }
        }
        if(!cb.empty()) source+="cbuffer Constants:register(b"+string(vs?"0":"1")+") {\n"+cb+"};\n";
        string inputs,setup,pack;
        string outputs="struct Link {float4 position:SV_POSITION;\n";
        unsigned slot=0;
        for(const auto& f:varyings) source+="static "+f.hlsl()+" g_"+f.name+";\n";
        for(const auto& f:layout) {
            outputs+=format("float4 v{}:TEXCOORD{};\n",slot,slot);
            auto member=format("z.v{}.{}",slot,string_view("xyzw").substr(0,f.width()));
            if(vs) pack+=member+"=g_"+f.name+";\n";
            else if(std::ranges::find(varyings,f.name,&Field::name)!=varyings.end()) setup+="g_"+f.name+"="+member+";\n";
            ++slot;
        }
        slot=0;
        for(const auto& f:attributes) {
            require(vs,"pixel attribute");
            source+="static "+f.hlsl()+" g_"+f.name+";\n";
            if(used && !used->contains(f.name)) {++slot;continue;}
            inputs+=format("{} a{}:ATTR{};\n",f.hlsl(),slot,slot);
            setup+=format("g_{}=v.a{};\n",f.name,slot++);
        }
        source+=outputs+"};\n";
        source+=vs?"static float4 g_gl_Position;\n":"static float4 g_gl_FragColor;\n";
        size_t pos=0;
        source+=translate(pos)+"\n";
        if(vs) {
            require(!inputs.empty(),"empty vertex input");
            source+="cbuffer Target:register(b2){float orientation;};\n";
            source+="struct Vertex {"+inputs+"};\nLink main(Vertex v) {\n"+setup+
                "g_main(); Link z=(Link)0; z.position=g_gl_Position; z.position.y*=orientation;\n"
                "z.position.z=0.5*(z.position.z+z.position.w);\n"+pack+"return z;}\n";
        } else source+="float4 main(Link z):SV_TARGET {\n"+setup+"g_main();return g_gl_FragColor;}\n";
        return source;
    }
};

void Stage::compile(const std::vector<Field>* signature,const std::set<string>* used) {
    const bool vs=type==0x8b31;
    Parser parser(source,vs);
    const auto& layoutFields=signature?*signature:parser.varyings;
    auto code=parser.hlsl(vs,layoutFields,used);
    ComPtr<ID3DBlob> error;
    bytecode.Reset();
    if(FAILED(D3DCompile(code.data(),code.size(),"generated",nullptr,nullptr,"main",vs?"vs_5_1":"ps_5_1",
                         D3DCOMPILE_ENABLE_STRICTNESS,0,&bytecode,&error)))
        throw Unsupported("D3DCompile "+logText(error.Get()));
    ComPtr<ID3D12ShaderReflection> reflection;
    checked(D3DReflect(bytecode->GetBufferPointer(),bytecode->GetBufferSize(),
                       IID_PPV_ARGS(&reflection)),"shader reflection");
    D3D12_SHADER_DESC desc{};
    checked(reflection->GetDesc(&desc),"shader description");
    attributes.clear();active.clear();samplers.clear();uniforms.clear();
    inputs.clear();outputs.clear();
    outputs=layoutFields;
    for(u32 i=0;i<desc.InputParameters;++i) {
        D3D12_SIGNATURE_PARAMETER_DESC d{};
        checked(reflection->GetInputParameterDesc(i,&d),"shader input");
        if(!d.ReadWriteMask) continue;
        if(vs) attributes[parser.attributes.at(d.SemanticIndex).name]=d.SemanticIndex;
        else if(string_view(d.SemanticName)=="TEXCOORD") inputs.push_back(layoutFields.at(d.SemanticIndex));
    }
    // FXC retains unused ATTR semantics in the input signature. D3D12 still
    // requires layout entries for them, while GLES exposes only active slots.
    if(vs && !used && attributes.size()!=parser.attributes.size()) {
        std::set<string> live;
        for(const auto& [key,_]:attributes) live.insert(key);
        compile(nullptr,&live);
        return;
    }
    bufferSize=0;
    for(u32 i=0;i<desc.ConstantBuffers;++i) {
        auto* cb=reflection->GetConstantBufferByIndex(i);
        D3D12_SHADER_BUFFER_DESC layout{};
        checked(cb->GetDesc(&layout),"uniform block");
        if(vs && string_view(layout.Name)=="Target") continue;
        require(layout.Size<=65536 && string_view(layout.Name)=="Constants","constant buffer limit");
        bufferSize=layout.Size;
        for(u32 k=0;k<layout.Variables;++k) {
            D3D12_SHADER_VARIABLE_DESC d{};
            checked(cb->GetVariableByIndex(k)->GetDesc(&d),"constant");
            if(d.uFlags&D3D_SVF_USED) active.emplace(string(d.Name).substr(2),d.StartOffset);
        }
    }
    for(u32 i=0;i<desc.BoundResources;++i) {
        D3D12_SHADER_INPUT_BIND_DESC d{};
        checked(reflection->GetResourceBindingDesc(i,&d),"binding");
        if(d.Type==D3D_SIT_TEXTURE) {
            require(d.BindPoint<16 && d.BindCount==1,"texture slot");
            samplers[string(d.Name).substr(4)]=d.BindPoint;
        }
    }
    for(auto& f:parser.parameters)
        if(active.contains(f.name) || samplers.contains(f.name)) uniforms.push_back(f);
}

struct Program {
    u32 vs=0,ps=0;
    bool linked=false,removed=false,character=false;
    int spriteTransform=-1;
    ComPtr<ID3DBlob> pixelCode;
    // Fixed state and attribute formats. Semantic indices and descriptor
    // counts are invariant until relink. Sampler state is bound separately.
    using Key=std::array<u8,14+16>;
    using Pipeline=ComPtr<ID3D12PipelineState>;
    struct Pending {
        Pipeline value;
        std::atomic<bool> ready{};
    };
    u32 hint{};
    std::map<Key,Pipeline> pipelines;
    std::map<Key,std::shared_ptr<Pending>> warming;
    std::map<string,u32> locations;
    struct Uniform {
        Field field;
        u32 index=0;
        int vo=-1,po=-1,texture=-1;
    };
    std::vector<Uniform> uniforms;
    std::map<string,u32> ids;
    Buffer vertex,pixel;
    std::array<u32,16> sampler{};
    std::array<bool,16> sampled{};
    u32 textureCount=0;

    void link(const Stage& v,const Stage& p) {
        require(v.bytecode && p.bytecode && v.type==0x8b31 && p.type==0x8b30,"invalid shader pair");
        for(const auto& f:p.inputs) {
            auto pos=std::ranges::find(v.outputs,f.name,&Field::name);
            if(pos==v.outputs.end() || pos->type!=f.type) throw Unsupported("GLSL varying "+f.name);
        }
        // GLES links by name. D3D requires the pixel signature to follow the
        // vertex packing even when one side declares unused extra varyings.
        pixelCode=p.bytecode;
        if(v.outputs!=p.outputs) {
            Stage matched;
            matched.type=p.type;matched.source=p.source;
            matched.compile(&v.outputs);
            require(matched.samplers==p.samplers && matched.active==p.active,"pixel binding mismatch");
            pixelCode=matched.bytecode;
        }
        std::set<u32> taken;
        for(auto& [name,_]:v.attributes) if(locations.contains(name))
            require(taken.insert(locations.at(name)).second,"duplicate attribute binding");
        for(auto& [name,_]:v.attributes) if(!locations.contains(name)) {
            u32 slot=0;
            while(taken.contains(slot)) ++slot;
            require(slot<16,"attribute location");
            locations[name]=slot;
            taken.insert(slot);
        }
        pipelines.clear();warming.clear();
        ids.clear();uniforms.clear();sampled.fill(false);sampler.fill(0);
        vertex.assign(up(std::max(1u,v.bufferSize),256),0);
        pixel.assign(up(std::max(1u,p.bufferSize),256),0);
        textureCount=0;
        auto add=[&](const Stage& stage) {
            for(const auto& f:stage.uniforms) {
                if(ids.contains(f.name)) {
                    const auto& prior=uniforms.at(ids.at(f.name)).field;
                    require(prior.type==f.type && prior.count==f.count,"inconsistent uniform");
                    continue;
                }
                ids.emplace(f.name,u32(uniforms.size()));
                for(u32 i=0;i<f.count;i++) {
                    if(f.count>1) ids.emplace(format("{}[{}]",f.name,i),u32(uniforms.size()));
                    Uniform u{f,i};
                    if(v.active.contains(f.name)) u.vo=int(v.active.at(f.name));
                    if(p.active.contains(f.name)) u.po=int(p.active.at(f.name));
                    if(p.samplers.contains(f.name)) {
                        auto slot=p.samplers.at(f.name);
                        sampled.at(slot)=true;
                        textureCount=std::max(textureCount,slot+1);
                        u.texture=int(slot);
                    }
                    uniforms.push_back(u);
                }
            }
        };
        add(v);add(p);
        // The game's 2D painter uses two affine rows. Its 3D programs
        // sometimes share the uniform name but take a full mat4.
        spriteTransform=-1;
        if(auto it=ids.find("inViewProjMatrix");it!=ids.end() && v.attributes.contains("inPos")) {
            const auto& u=uniforms.at(it->second);
            if(u.field.type=="vec3" && u.field.count==2 && u.vo>=0 && size_t(u.vo)+32<=vertex.size())
                spriteTransform=u.vo;
        }
        // Observation only. Recognize the character family by its live uniforms
        // and LOD source, independent of object IDs or compilation order.
        character=ids.contains("diffuseMap") && ids.contains("maskMap") && ids.contains("alphaMap") &&
                  ids.contains("fMatSpecularPower") && ids.contains("inPLightPos") &&
                  p.source.find("DU_inMeshLod")!=string::npos;
        linked=true;
    }
    void update(Cpu& cpu,string_view name,u32 id,u32 b) {
        if(id==UINT32_MAX) return;
        const auto& u=uniforms.at(id);
        const auto& f=u.field;
        if(u.texture>=0) {
            require(name=="glUniform1i" && b<16,"sampler assignment");
            sampler.at(u.texture)=b;return;
        }
        const auto w=f.width();
        const auto matrix=w==16;
        const auto integer=f.type=="int";
        const auto bulk=name.ends_with("v");
        const auto n=bulk?b:1u;
        if(!n) return;
        if(matrix) require(name=="glUniformMatrix4fv" && !cpu.arg(2),"matrix assignment");
        else require(name==format("glUniform{}{}{}",w,integer?"i":"f",bulk?"v":""),"uniform type");
        require(n<=64,"uniform upload count");
        const u32 limited=std::min(n,f.count-u.index);
        for(u32 j=0;j<limited;++j) {
            std::array<u32,16> words{};
            const u32 length=w*4;
            if(bulk) cpu.get(cpu.arg(matrix?3:2)+j*length,{reinterpret_cast<u8*>(words.data()),length});
            else if(integer) words[0]=b;
            else for(u32 i=0;i<w;++i) words[i]=u32(cpu.reg(UC_ARM64_REG_S0+i));
            auto write=[&](Buffer& dest,int off) {
                if(off<0) return;
                const auto start=off+(u.index+j)*(matrix?64:16);
                require(start+length<=dest.size(),"uniform bounds");
                std::memcpy(dest.data()+start,words.data(),length);
            };
            write(vertex,u.vo);write(pixel,u.po);
        }
    }
};
} // namespace glsl
