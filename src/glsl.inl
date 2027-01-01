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
            "cross","clamp","min","max","pow","cos","sin","abs","step","sgDayGrade","sgBumpSpec"};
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

    static constexpr const char* psHelpers=R"(
cbuffer Target:register(b2){float sgOrientation;float sgEnhanced;float sgHdrOut;float sgBoost;};
float3 sgSrgbToLinear(float3 c) {
    c=max(c,0.0);
    return lerp(c/12.92,pow((c+0.055)/1.055,2.4),step(0.04045,c));
}
float3 sgLinearToSrgb(float3 c) {
    c=max(c,0.0);
    return lerp(c*12.92,1.055*pow(c,1.0/2.4)-0.055,step(0.0031308,c));
}
float sgLuma(float3 c) {return dot(c,float3(0.2126,0.7152,0.0722));}
float3 sgDayGrade(float3 col,float3 lum,float3 gam,float mLum,float mGam) {
    float3 lumMul=lum*mLum+(1.0-mLum);
    float3 gamAdd=gam*mGam;
    if(sgEnhanced<0.5) return col*lumMul+(1.0-col)*gamAdd;
    float3 graded=max(col,0.0)*lumMul;
    float l=sgLuma(graded);
    return graded+gamAdd*(0.10+0.18*saturate(l*2.2));
}
static const float3x3 sgAcesIn={
    {0.59719,0.35458,0.04823},
    {0.07600,0.90834,0.01566},
    {0.02840,0.13383,0.83777}
};
static const float3x3 sgAcesOut={
    { 1.60475,-0.53108,-0.07367},
    {-0.10208, 1.10813,-0.00605},
    {-0.00327,-0.07276, 1.07602}
};
float3 sgPbrNeutral(float3 color) {
    color=max(color,0.0);
    const float startCompression=0.8-0.04;
    const float desaturation=0.15;
    float x=min(color.r,min(color.g,color.b));
    float offset=(x<0.08?x-6.25*x*x:0.04)*0.40;
    color-=offset;
    float peak=max(color.r,max(color.g,color.b));
    if(peak<startCompression) return saturate(color);
    const float d=1.0-startCompression;
    float newPeak=1.0-d*d/(peak+d-startCompression);
    color*=newPeak/peak;
    float g=1.0-1.0/(desaturation*(peak-newPeak)+1.0);
    return saturate(lerp(color,newPeak.xxx,g));
}
float3 sgTonemap(float3 color) {
    float3 neutral=sgPbrNeutral(max(color*1.12,0.0));
    float3 aces=max(color*1.26,0.0);
    aces=mul(sgAcesIn,aces);
    float3 a=aces*(aces+0.0245786)-0.000090537;
    float3 b=aces*(0.983729*aces+0.4329510)+0.238081;
    aces=saturate(mul(sgAcesOut,a/b));
    return saturate(lerp(neutral,aces,0.40));
}
float3 sgApplyNormalMap(float3 N,float3 dp1,float3 dp2,float2 duv1,float2 duv2,float3 nmRaw,float strength) {
    float3 nm=nmRaw*2.0-1.0;
    float len2=dot(nm,nm);
    if(nmRaw.z<=0.55 || len2<=0.15 || length(nmRaw-1.0)<=0.05) return N;
    float3 dp2perp=cross(dp2,N),dp1perp=cross(N,dp1);
    float3 T=dp2perp*duv1.x+dp1perp*duv2.x;
    float3 B=dp2perp*duv1.y+dp1perp*duv2.y;
    float m=max(dot(T,T),dot(B,B));
    if(m<1e-20) return N;
    float invmax=rsqrt(m);
    float3x3 tbn=float3x3(T*invmax,B*invmax,N);
    return normalize(mul(float3(nm.xy*strength,max(nm.z,0.15)),tbn));
}
float3 sgMicroBump(float3 N,float3 dp1,float3 dp2,float dhx,float dhy,float strength) {
    float3 r1=cross(dp2,N),r2=cross(N,dp1);
    float det=dot(dp1,r1);
    if(abs(det)<1e-20) return N;
    float3 surfGrad=(r1*dhx+r2*dhy)/det;
    float g2=dot(surfGrad,surfGrad);
    float damp=rcp(1.0+g2*4.0);
    return normalize(N-surfGrad*(strength*damp));
}
float sgGGXScalar(float3 N,float3 V,float3 L,float roughness) {
    float NdotL=saturate(dot(N,L));
    float NdotV=max(dot(N,V),1e-4);
    float3 H=normalize(L+V);
    float NdotH=saturate(dot(N,H));
    float a=max(roughness*roughness,0.0025);
    float a2=a*a;
    float denom=NdotH*NdotH*(a2-1.0)+1.0;
    float D=a2/(3.14159265*denom*denom+1e-6);
    float gv=NdotL*sqrt(NdotV*NdotV*(1.0-a2)+a2);
    float gl=NdotV*sqrt(NdotL*NdotL*(1.0-a2)+a2);
    float Vis=0.5/max(gv+gl,1e-4);
    return D*Vis;
}
float sgBumpSpec(float3 N,float3 V,float3 L,float diffLight,float orig) {
    if(sgEnhanced<0.5) return orig;
    float VdotH=saturate(dot(V,normalize(L+V)));
    float F=0.04+0.96*pow(1.0-VdotH,5.0);
    return 0.35*sgGGXScalar(N,V,L,0.78)*F*diffLight;
}
float3 sgShadePBR(float3 albedoLin,float3 N,float3 V,float3 L,float3 upDir,
                  float3 keyLightLin,float3 ambiLin,float roughness,float metallic,float envSpecScale) {
    float NdotV=max(dot(N,V),1e-4);
    float NdotLraw=dot(N,L);
    float NdotL=saturate(NdotLraw);
    float wrapDiff=saturate((NdotLraw+0.08)/1.08);
    float3 H=normalize(L+V);
    float NdotH=saturate(dot(N,H));
    float VdotH=saturate(dot(V,H));
    float3 F0=lerp(float3(0.04,0.04,0.04),albedoLin,metallic);
    float3 F=F0+(1.0-F0)*pow(1.0-VdotH,5.0);
    float a=max(roughness*roughness,0.0025);
    float a2=a*a;
    float denom=NdotH*NdotH*(a2-1.0)+1.0;
    float D=a2/(3.14159265*denom*denom+1e-6);
    float gv=NdotL*sqrt(NdotV*NdotV*(1.0-a2)+a2);
    float gl=NdotV*sqrt(NdotL*NdotL*(1.0-a2)+a2);
    float Vis=0.5/max(gv+gl,1e-4);
    float3 spec=(D*Vis)*F*NdotL*keyLightLin;
    float3 kD=(1.0-F)*(1.0-metallic);
    float3 diff=kD*albedoLin*wrapDiff*keyLightLin*(1.0/3.14159265)*2.15;
    float hemi=0.5+0.5*clamp(dot(N,upDir),-1.0,1.0);
    float3 envDiff=lerp(ambiLin*float3(0.74,0.63,0.52),ambiLin*float3(1.12,1.16,1.24),hemi);
    float3 R=reflect(-V,N);
    float skyR=clamp(dot(R,upDir),-1.0,1.0);
    float3 groundEnv=ambiLin*float3(0.48,0.38,0.30);
    float3 horizonEnv=lerp(ambiLin,float3(0.95,0.78,0.58),0.35)*1.15;
    float3 skyEnv=lerp(horizonEnv,float3(0.48,0.68,0.95)*max(sgLuma(ambiLin)*1.4,0.22),smoothstep(0.0,0.65,max(skyR,0.0)));
    float3 envRefl=skyR>=0.0?skyEnv:lerp(horizonEnv,groundEnv,smoothstep(0.0,0.5,-skyR));
    float3 Fr=F0+(max(float3(1.0-roughness,1.0-roughness,1.0-roughness),F0)-F0)*pow(1.0-NdotV,5.0);
    float specAtten=lerp(1.0,0.18,roughness*roughness)*envSpecScale;
    float3 ambient=kD*albedoLin*envDiff*1.28+Fr*envRefl*specAtten;
    return max(diff+spec+ambient,0.0);
}
)";

    static void replaceTokenSeq(Tokens& stream,const Tokens& from,const Tokens& to) {
        for(;;) {
            auto p=std::ranges::search(stream,from);
            if(p.empty()) break;
            auto at=stream.erase(p.begin(),p.end());
            stream.insert(at,to.begin(),to.end());
        }
    }

    string emitEnhancedBlock(const string& body) const {
        auto has=[&](string_view name){return variables.contains(string(name));};
        auto used=[&](string_view name){return body.find(name)!=string::npos;};
        const bool canGrade=has("Gamma") && has("Luminance");
        const bool canFog=has("fogRatio") && has("inFogColor");
        const bool canOmni=has("OmniLightColorIntensity");
        const bool skyDome=has("diffuseMap") && has("alphaMap") && has("inFogColor") &&
                           canGrade && !has("lightMap") && !has("inNormal") &&
                           !has("normalMap") && !has("maskMap") && !has("fogRatio");
        // Family 1: Main character (no normalMap, maskMap.r=spec, maskMap.g=selfIllum)
        const bool isHero=has("diffuseMap") && has("maskMap") && !has("normalMap") &&
                          has("fMatSpecularPower") && has("fv_Ambi_RGB") && has("inMatColor") &&
                          has("fMatSelfIllumMul") && has("fMatSelfIllumCol") && has("Texcoord") &&
                          canOmni && canGrade && used("tex_diffuseMap") && used("tex_maskMap");
        // Family 3: Weapons (normalMap + maskMap.b metal + maskMap.r spec)
        const bool isWeapon=has("normalMap") && has("diffuseMap") && has("maskMap") &&
                            (has("Ambi_RGB") || has("fv_Ambi_RGB")) && has("Texcoord") &&
                            !has("RimLightColor") && used("fvMatSpecularMetal") &&
                            used("tex_normalMap") && used("tex_diffuseMap") && used("tex_maskMap");
        // Family 2: NPCs & Cinematics (normalMap previously disabled via 0.0001 hack)
        const bool isNpc=!isWeapon && has("normalMap") && has("diffuseMap") && has("maskMap") &&
                         has("fv_Ambi_RGB") && has("Texcoord") && !has("RimLightColor") &&
                         !has("effectMap") && !has("Ambi_RGB") &&
                         used("tex_normalMap") && used("tex_diffuseMap") && used("tex_maskMap");
        // Family 4a: Dynamic props & lit objects (diffuse only, per-vertex spec)
        const bool isDynProp=!isHero && !isWeapon && !isNpc && has("diffuseMap") && has("Texcoord") &&
                             !has("normalMap") && !has("maskMap") && !has("nDistrib") &&
                             has("Color") && has("fvSpecLight") && used("tex_diffuseMap");
        // Family 4b: Self-illum masked props (vxl_diffuse_mask_selfillum)
        const bool isMaskedProp=!isHero && !isWeapon && !isNpc && !isDynProp &&
                                has("diffuseMap") && has("maskMap") && !has("normalMap") &&
                                has("Texcoord") && has("fvSpecLight") && has("Color") &&
                                canGrade && canFog && used("tex_diffuseMap") && used("tex_maskMap");
        // Family 4c: Bumpy mask props (pxl_diffuse_mask_bump)
        const bool isBumpProp=!isHero && !isWeapon && !isNpc && !isDynProp && !isMaskedProp &&
                              has("normalMap") && has("diffuseMap") && has("maskMap") &&
                              has("Texcoord") && has("fv_Ambi_RGB") && has("fv_Spec_RGB") &&
                              !has("RimLightColor") && canGrade && canFog &&
                              used("tex_normalMap") && used("tex_diffuseMap") && used("tex_maskMap");

        string out="bool sgIsLinear=false;\n";
        if(isHero || isWeapon || isNpc || isDynProp || isMaskedProp || isBumpProp) {
            out+="float3 sgDp1=ddx(-z.sg_view.xyz),sgDp2=ddy(-z.sg_view.xyz);\n";
            out+="float2 sgDuv1=ddx(g_Texcoord),sgDuv2=ddy(g_Texcoord);\n";
            out+="float4 sgDiffS=tex_diffuseMap.Sample(smp_diffuseMap,g_Texcoord);\n";
            out+="float sgDhx=ddx(sgLuma(sgDiffS.rgb)),sgDhy=ddy(sgLuma(sgDiffS.rgb));\n";
            out+="if(sgEnhanced>0.5 && z.sg_nrm.w>0.5 && z.sg_view.w>0.5 && z.sg_light.w>0.5){\n";
            out+="float3 sgV=normalize(z.sg_view.xyz);\n";
            out+="float3 sgL=normalize(z.sg_light.xyz);\n";
            out+="float3 sgU=z.sg_up.w>0.5?normalize(z.sg_up.xyz):float3(0.0,1.0,0.0);\n";
            out+="float3 sgN0=normalize(z.sg_nrm.xyz);\n";
            if(isHero) {
                const bool moveUv=has("MoveUV");
                const bool hasAlpha=has("alphaMap");
                const bool outdoor=used("g_OmniLightColorIntensity * min");
                out+=string("float4 sgMk=tex_maskMap.Sample(smp_maskMap,g_Texcoord);\n");
                out+=moveUv?"float sgSelf=tex_maskMap.Sample(smp_maskMap,g_MoveUV).g;\n":"float sgSelf=sgMk.g;\n";
                if(hasAlpha) out+="float sgA=tex_alphaMap.Sample(smp_alphaMap,g_Texcoord).r;\n";
                else out+="float sgA=sgDiffS.a;\n";
                out+="float3 sgN=sgMicroBump(sgN0,sgDp1,sgDp2,sgDhx,sgDhy,0.22);\n";
                out+="float3 sgBaseS=sgDiffS.rgb*g_inMatColor.rgb;\n";
                out+="float3 sgAlb=sgSrgbToLinear(sgBaseS);\n";
                out+="float3 sgAmbi=sgSrgbToLinear(max(g_fv_Ambi_RGB,0.08));\n";
                out+="float sgMkR=saturate(sgMk.r);\n";
                out+="float sgMet=smoothstep(0.72,0.96,sgMkR)*0.65;\n";
                out+="float sgRgh=clamp(lerp(0.86,0.34,sgMkR),0.30,0.90);\n";
                out+="float sgLumA=(g_fv_Ambi_RGB.r+g_fv_Ambi_RGB.g+g_fv_Ambi_RGB.b)/3.0;\n";
                out+="float3 sgKey=max(sgAmbi,0.05)*clamp(1.35+sgLumA*1.6,1.2,2.8);\n";
                out+="float3 sgShaded=sgShadePBR(sgAlb,sgN,sgV,sgL,sgU,sgKey,sgAmbi,sgRgh,sgMet,0.75);\n";
                out+="float3 sgOmni=sgSrgbToLinear(max(g_OmniLightColorIntensity,0.0));\n";
                if(outdoor) out+="sgShaded+=sgOmni*min(sgAlb.r+0.45,1.0)*0.85;\n";
                else out+="sgShaded+=sgAlb*sgOmni;\n";
                out+="float3 sgEm=sgAlb*max(sgSelf*g_fMatSelfIllumMul,0.0)*(g_fMatSelfIllumCol*sgSelf+1.0)*1.35;\n";
                out+="float3 sgCol=lerp(sgShaded,sgAlb*1.15+sgEm,saturate(sgSelf));\n";
                out+="sgCol=sgDayGrade(sgCol,g_Luminance,g_Gamma,0.5,0.5);\n";
                out+="g_gl_FragColor=float4(sgCol,sgA);sgIsLinear=true;\n";
            } else if(isNpc) {
                out+="float4 sgNmRaw=tex_normalMap.Sample(smp_normalMap,g_Texcoord);\n";
                out+="float sgMkR=saturate(tex_maskMap.Sample(smp_maskMap,g_Texcoord).r);\n";
                out+="float3 sgN=sgApplyNormalMap(sgN0,sgDp1,sgDp2,sgDuv1,sgDuv2,sgNmRaw.xyz,0.92);\n";
                out+="if(all(sgN==sgN0)) sgN=sgMicroBump(sgN0,sgDp1,sgDp2,sgDhx,sgDhy,0.18);\n";
                out+=has("tintRGB")?"float3 sgAlb=sgSrgbToLinear(sgDiffS.rgb*g_tintRGB);\n":"float3 sgAlb=sgSrgbToLinear(sgDiffS.rgb);\n";
                out+="float3 sgAmbi=sgSrgbToLinear(max(g_fv_Ambi_RGB,0.08));\n";
                out+="float sgMet=smoothstep(0.75,0.96,sgMkR)*0.55;\n";
                out+="float sgRgh=clamp(lerp(0.86,0.36,sgMkR),0.32,0.90);\n";
                out+="float sgLumA=(g_fv_Ambi_RGB.r+g_fv_Ambi_RGB.g+g_fv_Ambi_RGB.b)/3.0;\n";
                out+="float3 sgKey=max(sgAmbi,0.05)*clamp(1.35+sgLumA*1.6,1.2,2.8);\n";
                out+="float3 sgCol=sgShadePBR(sgAlb,sgN,sgV,sgL,sgU,sgKey,sgAmbi,sgRgh,sgMet,0.72);\n";
                if(canOmni) out+="sgCol+=sgSrgbToLinear(max(g_OmniLightColorIntensity,0.0))*min(sgAlb.r+0.45,1.0)*0.85;\n";
                if(canFog) out+="sgCol=lerp(sgCol,sgSrgbToLinear(g_inFogColor),saturate(g_fogRatio));\n";
                if(canGrade) out+="sgCol=sgDayGrade(sgCol,g_Luminance,g_Gamma,0.5,0.5);\n";
                out+="g_gl_FragColor=float4(sgCol,sgDiffS.a);sgIsLinear=true;\n";
            } else if(isWeapon) {
                const bool hasEffect=has("effectMap") && has("MoveUV");
                const bool hasMatCol=has("inMatColor");
                const string ambiExpr=has("Ambi_RGB")?"g_Ambi_RGB":"g_fv_Ambi_RGB";
                out+="float4 sgNmRaw=tex_normalMap.Sample(smp_normalMap,g_Texcoord);\n";
                out+="float4 sgMk=tex_maskMap.Sample(smp_maskMap,g_Texcoord);\n";
                out+="float3 sgN=sgApplyNormalMap(sgN0,sgDp1,sgDp2,sgDuv1,sgDuv2,sgNmRaw.xyz,1.0);\n";
                out+=has("alphaMap")?"float sgA=tex_alphaMap.Sample(smp_alphaMap,g_Texcoord).r;\n":"float sgA=sgDiffS.a;\n";
                out+=hasMatCol?"float3 sgBaseS=sgDiffS.rgb*g_inMatColor.rgb;\n":"float3 sgBaseS=sgDiffS.rgb;\n";
                out+="float3 sgAlb=sgSrgbToLinear(sgBaseS);\n";
                out+="float3 sgAmbi=sgSrgbToLinear(max("+ambiExpr+",0.10));\n";
                out+="float sgMet=saturate(sgMk.b*1.15);\n";
                out+="float sgRgh=clamp(lerp(0.80,0.22,saturate(sgMk.r)),0.18,0.88);\n";
                out+="float3 sgKey=max(sgAmbi,0.08)*2.4;\n";
                out+="float3 sgCol=sgShadePBR(sgAlb,sgN,sgV,sgL,sgU,sgKey,sgAmbi*1.15,sgRgh,sgMet,1.0);\n";
                if(canOmni) out+="sgCol+=sgSrgbToLinear(max(g_OmniLightColorIntensity,0.0))*min(sgAlb.r+0.45,1.0)*0.85;\n";
                if(hasEffect) out+="float3 sgEf=sgSrgbToLinear(tex_effectMap.Sample(smp_effectMap,g_MoveUV).rgb);sgCol=lerp(sgCol,sgEf*1.35,saturate(sgMk.g));\n";
                if(canFog) out+="sgCol=lerp(sgCol,sgSrgbToLinear(g_inFogColor),saturate(g_fogRatio));\n";
                if(canGrade) out+="sgCol=sgDayGrade(sgCol,g_Luminance,g_Gamma,0.5,0.5);\n";
                out+="g_gl_FragColor=float4(sgCol,sgA);sgIsLinear=true;\n";
            } else if(isDynProp || isMaskedProp) {
                out+="float3 sgN=sgMicroBump(sgN0,sgDp1,sgDp2,sgDhx,sgDhy,0.20);\n";
                out+="float3 sgAlb=sgSrgbToLinear(sgDiffS.rgb);\n";
                out+="float3 sgAmbi=sgSrgbToLinear(clamp(g_Color*0.42,0.06,0.34));\n";
                out+="float3 sgKey=max(sgAmbi,0.05)*2.6;\n";
                if(isMaskedProp) {
                    out+="float4 sgMk=tex_maskMap.Sample(smp_maskMap,g_Texcoord);\n";
                    out+="float sgRgh=clamp(lerp(0.86,0.38,saturate(sgMk.r)),0.35,0.90);\n";
                    out+="float3 sgCol=sgShadePBR(sgAlb,sgN,sgV,sgL,sgU,sgKey,sgAmbi,sgRgh,0.0,0.65)+sgAlb*sgMk.g*1.3;\n";
                } else {
                    out+="float3 sgCol=sgShadePBR(sgAlb,sgN,sgV,sgL,sgU,sgKey,sgAmbi,0.78,0.0,0.55);\n";
                }
                if(canFog) out+="sgCol=lerp(sgCol,sgSrgbToLinear(g_inFogColor),saturate(g_fogRatio));\n";
                if(canGrade) out+="sgCol=sgDayGrade(sgCol,g_Luminance,g_Gamma,1.0,1.0);\n";
                out+="g_gl_FragColor=float4(sgCol,sgDiffS.a);sgIsLinear=true;\n";
            } else if(isBumpProp) {
                out+="float4 sgNmRaw=tex_normalMap.Sample(smp_normalMap,g_Texcoord);\n";
                out+="float sgMkR=saturate(tex_maskMap.Sample(smp_maskMap,g_Texcoord).r);\n";
                out+="float3 sgN=sgApplyNormalMap(sgN0,sgDp1,sgDp2,sgDuv1,sgDuv2,sgNmRaw.xyz,0.95);\n";
                out+="float3 sgAlb=sgSrgbToLinear(sgDiffS.rgb);\n";
                out+="float3 sgAmbi=sgSrgbToLinear(max(g_fv_Ambi_RGB,0.05));\n";
                out+="float3 sgKeyRaw=sgSrgbToLinear(max(g_inPLightDiffuse[0],0.0));\n";
                out+="float3 sgKey=sgLuma(sgKeyRaw)>0.01?sgKeyRaw*1.6:max(sgAmbi,0.04)*2.6;\n";
                out+="float sgRgh=clamp(lerp(0.84,0.34,sgMkR),0.30,0.88);\n";
                out+="float3 sgCol=sgShadePBR(sgAlb,sgN,sgV,sgL,sgU,sgKey,sgAmbi,sgRgh,0.0,0.70);\n";
                out+="sgCol=lerp(sgCol,sgSrgbToLinear(g_inFogColor),saturate(g_fogRatio));\n";
                out+="sgCol=sgDayGrade(sgCol,g_Luminance,g_Gamma,1.0,1.0);\n";
                out+="g_gl_FragColor=float4(sgCol,sgDiffS.a);sgIsLinear=true;\n";
            }
            out+="}\n";
        }
        out+="if(sgHdrOut>0.5){\n";
        out+="if(!sgIsLinear){\n";
        out+="g_gl_FragColor.rgb=sgSrgbToLinear(max(g_gl_FragColor.rgb,0.0));\n";
        if(skyDome) out+="g_gl_FragColor.rgb*=1.0+0.42*smoothstep(0.55,1.0,sgLuma(g_gl_FragColor.rgb));\n";
        out+="}else{g_gl_FragColor.rgb=max(g_gl_FragColor.rgb,0.0);}\n";
        out+="g_gl_FragColor.a=saturate(g_gl_FragColor.a);\n";
        out+="}\n";
        out+="if(sgHdrOut<0.5 && sgEnhanced>0.5){\n";
        out+="if(!sgIsLinear){\n";
        out+="float3 sgLin=sgSrgbToLinear(max(g_gl_FragColor.rgb,0.0));\n";
        if(skyDome) out+="sgLin*=1.0+0.42*smoothstep(0.55,1.0,sgLuma(sgLin));\n";
        out+="g_gl_FragColor.rgb=sgLinearToSrgb(sgTonemap(sgLin));\n";
        out+="}else{g_gl_FragColor.rgb=sgLinearToSrgb(sgTonemap(max(g_gl_FragColor.rgb,0.0)));}\n";
        out+="g_gl_FragColor.a=saturate(g_gl_FragColor.a);\n";
        out+="}\n";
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
        outputs+="float4 sg_nrm:ENH0;\nfloat4 sg_view:ENH1;\nfloat4 sg_light:ENH2;\nfloat4 sg_up:ENH3;\n";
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
        Tokens work=tokens;
        if(!vs) {
            replaceTokenSeq(work,
                {"Col",".","rgb","=","(","Col",".","rgb","*","(","Luminance",")",")","+","(","(","1.0","-","Col",".","rgb",")","*","(","Gamma",")",")",";"},
                {"Col",".","rgb","=","sgDayGrade","(","Col",".","rgb",",","Luminance",",","Gamma",",","1.0",",","1.0",")",";"});
            replaceTokenSeq(work,
                {"Col",".","rgb","=","(","Col",".","rgb","*","(","Luminance","*","modifLumf","+","(","1.0","-","modifLumf",")",")",")","+","(","(","1.0","-","Col",".","rgb",")","*","(","Gamma","*","modifGamf",")",")",";"},
                {"Col",".","rgb","=","sgDayGrade","(","Col",".","rgb",",","Luminance",",","Gamma",",","modifLumf",",","modifGamf",")",";"});
            replaceTokenSeq(work,
                {"Col",".","rgb","=","(","Col",".","rgb",")","+","(","(","1.0","-","Col",".","rgb",")","*","(","Gamma",")",")",";"},
                {"Col",".","rgb","=","sgDayGrade","(","Col",".","rgb",",","vec3","(","1.0",")",",","Gamma",",","1.0",",","1.0",")",";"});
            if(variables.contains("ViewDirection") && variables.contains("NMcol") == false &&
               !std::ranges::search(work,Tokens{"specLight","=","diffLight","*","pow","(","max","(","NdotL",",","0.0",")",",","1.0",")","/","2.0",";"}).empty()) {
                replaceTokenSeq(work,
                    {"specLight","=","diffLight","*","pow","(","max","(","NdotL",",","0.0",")",",","1.0",")","/","2.0",";"},
                    {"specLight","=","sgBumpSpec","(","NMcol",",","normalize","(","ViewDirection",")",",","fvLightDirection",",","diffLight",",","diffLight","*","pow","(","max","(","NdotL",",","0.0",")",",","1.0",")","/","2.0",")",";"});
            }
        }
        size_t pos=0;
        const auto savedTokens=tokens;
        const_cast<Parser*>(this)->tokens=std::move(work);
        string body=translate(pos);
        const_cast<Parser*>(this)->tokens=savedTokens;
        if(!vs) source+=psHelpers;
        source+=body+"\n";
        if(vs) {
            require(!inputs.empty(),"empty vertex input");
            auto liveAttr=[&](string_view name){return variables.contains(string(name)) && (!used || used->contains(string(name))) && body.find("g_"+string(name))!=string::npos;};
            auto liveUni=[&](string_view name){return variables.contains(string(name)) && body.find("g_"+string(name))!=string::npos;};
            const bool hasPos=liveAttr("inPos");
            const bool hasNrm=liveAttr("inNormal");
            const bool hasCam=hasPos && liveUni("inCameraPos");
            const bool hasLight=hasPos && liveUni("inPLightPos");
            const bool hasMvp=liveUni("inWorldViewProjMatrix");
            string enh;
            if(hasNrm) enh+="z.sg_nrm=float4(g_inNormal.xyz,1.0);\n";
            if(hasCam) enh+="z.sg_view=float4(g_inCameraPos-g_inPos.xyz,1.0);\n";
            if(hasLight) enh+="z.sg_light=float4(g_inPLightPos[0]-g_inPos.xyz,1.0);\n";
            if(hasMvp) enh+="float3 sgUpR=float3(g_inWorldViewProjMatrix._m10,g_inWorldViewProjMatrix._m11,g_inWorldViewProjMatrix._m12);z.sg_up=dot(sgUpR,sgUpR)>1e-8?float4(normalize(sgUpR),1.0):float4(0,1,0,0);\n";
            source+="cbuffer Target:register(b2){float orientation;float enhancedMode;float hdrOutput;float boost;};\n";
            source+="struct Vertex {"+inputs+"};\nLink main(Vertex v) {\n"+setup+
                "g_main(); Link z=(Link)0; z.position=g_gl_Position; z.position.y*=orientation;\n"
                "z.position.z=0.5*(z.position.z+z.position.w);\n"+pack+enh+"return z;}\n";
        } else source+="float4 main(Link z):SV_TARGET {\n"+setup+"g_main();\n"+emitEnhancedBlock(body)+"return g_gl_FragColor;}\n";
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
        if(string_view(layout.Name)=="Target") continue;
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
    int lightPosOffset=-1,cameraPosOffset=-1;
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
        lightPosOffset=-1;
        if(auto it=ids.find("inPLightPos");it!=ids.end()) {
            const auto& u=uniforms.at(it->second);
            if(u.field.type=="vec3" && u.vo>=0 && size_t(u.vo)+12<=vertex.size()) lightPosOffset=u.vo;
        }
        cameraPosOffset=-1;
        if(auto it=ids.find("inCameraPos");it!=ids.end()) {
            const auto& u=uniforms.at(it->second);
            if(u.field.type=="vec3" && u.vo>=0 && size_t(u.vo)+12<=vertex.size()) cameraPosOffset=u.vo;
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
