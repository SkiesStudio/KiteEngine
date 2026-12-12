#include <Kite/RHIEnvironment.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <array>
#include <cmath>
#include <cctype>
#include <cstring>
#include <glm/gtc/constants.hpp>
#include <iomanip>
#include <sstream>

namespace Kite {
using namespace RHI;
namespace {
constexpr size_t kEnvironmentGenerationCacheLimit=4;

std::string SettingsKey(const EnvironmentBakeSettings& s) {
    return std::to_string(s.EnvironmentSize)+":"+std::to_string(s.IrradianceSize)+":"+std::to_string(s.PrefilterSize)+":"+
        std::to_string(s.PrefilterMips)+":"+std::to_string(s.BRDFSize)+":"+std::to_string(s.Samples);
}
std::string ProceduralKey(const RenderSkyboxData& sky) {
    std::ostringstream out;out<<std::setprecision(9)
        <<sky.SunDirection.x<<','<<sky.SunDirection.y<<','<<sky.SunDirection.z<<'|'
        <<sky.SunColor.x<<','<<sky.SunColor.y<<','<<sky.SunColor.z<<'|'
        <<sky.ZenithColor.x<<','<<sky.ZenithColor.y<<','<<sky.ZenithColor.z<<'|'
        <<sky.HorizonColor.x<<','<<sky.HorizonColor.y<<','<<sky.HorizonColor.z<<'|'
        <<sky.GroundColor.x<<','<<sky.GroundColor.y<<','<<sky.GroundColor.z<<'|'
        <<sky.SunSize<<','<<sky.SunGlow<<','<<sky.Turbidity<<'|'
        <<sky.Intensity<<','<<sky.Exposure;
    return out.str();
}
bool Upload(const BakedEnvironment& data,RHIEnvironmentGeneration& generation) {
    const EnvironmentCube* cubes[]{&data.Radiance,&data.Irradiance,&data.Prefilter};
    std::shared_ptr<RHITexture>* targets[]{&generation.Radiance,&generation.Irradiance,&generation.Prefilter};
    std::array<std::vector<nri::TextureSubresourceUploadDesc>,4> subresources;
    std::array<nri::TextureUploadDesc,4> uploads{};
    for(size_t i=0;i<4;++i) {
        auto texture=std::make_shared<RHITexture>();RHITextureDesc description;
        if(i<3)description=RHITextureDesc::Cubemap(cubes[i]->Faces[0][0].Size,static_cast<uint32_t>(cubes[i]->Faces[0].size()),RHITextureFormat::RGBA32_FLOAT,"EnvironmentCube");
        else {description.Width=description.Height=data.BRDF.Size;description.Format=RHITextureFormat::RGBA32_FLOAT;description.Usage=RHITextureUsage::ShaderResource;description.DebugName="EnvironmentBRDF";}
        if(!texture->Init(description))return false;
        auto add=[&](const EnvironmentMip& mip) {
            nri::TextureSubresourceUploadDesc sub{};sub.slices=mip.Pixels.data();sub.sliceNum=1;
            sub.rowPitch=mip.Size*16;sub.slicePitch=mip.Size*mip.Size*16;subresources[i].push_back(sub);
        };
        if(i<3)for(const auto& face:cubes[i]->Faces)for(const auto& mip:face)add(mip);
        else add(data.BRDF);
        uploads[i].texture=texture->GetNative();uploads[i].subresources=subresources[i].data();uploads[i].planes=nri::PlaneBits::COLOR;
        uploads[i].after={nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE,nri::StageBits::ALL};
        if(i<3)*targets[i]=std::move(texture);else generation.BRDF=std::move(texture);
    }
    return RHIDevice::Get().UploadData(uploads.data(),4,nullptr,0)==nri::Result::SUCCESS;
}

glm::vec3 DirectionFromAzEl(float azimuthDeg,float elevationDeg) {
    const float az=glm::radians(azimuthDeg),el=glm::radians(elevationDeg);
    const float ce=std::cos(el);
    return glm::normalize(glm::vec3(std::sin(az)*ce,std::sin(el),std::cos(az)*ce));
}

bool GenerateBuiltinStudioHDRImage(const std::string& builtinId,uint32_t width,uint32_t height,DecodedImage& output) {
    const bool neutral=(builtinId=="builtin://studio_neutral");
    const glm::vec3 keyDir=DirectionFromAzEl(38.0f,42.0f);
    const glm::vec3 fillDir=DirectionFromAzEl(-125.0f,22.0f);
    const glm::vec3 rimDir=DirectionFromAzEl(-155.0f,62.0f);
    const glm::vec3 topDir(0.0f,1.0f,0.0f);

    DecodedImage candidate;candidate.HDR=true;candidate.SourceChannels=4;candidate.Options={};
    ImageMipData mip{width,height};mip.Pixels.resize(size_t(width)*height*16);
    auto softboxLobe=[](const glm::vec3& dir,const glm::vec3& center,float cosInner,float cosOuter) {
        const float c=glm::dot(dir,center);
        const float t=std::clamp((c-cosOuter)/std::max(cosInner-cosOuter,1e-4f),0.0f,1.0f);
        return t*t*(3.0f-2.0f*t);
    };
    for(uint32_t y=0;y<height;++y) for(uint32_t x=0;x<width;++x) {
        const float u=(float(x)+0.5f)/float(width),v=(float(y)+0.5f)/float(height);
        const float phi=(u-0.5f)*glm::two_pi<float>(),theta=v*glm::pi<float>();
        const glm::vec3 dir(std::cos(phi)*std::sin(theta),std::cos(theta),std::sin(phi)*std::sin(theta));
        const float hemi=std::clamp(dir.y*0.5f+0.5f,0.0f,1.0f);
        glm::vec3 rad=neutral
            ? glm::mix(glm::vec3(0.05f,0.055f,0.065f),glm::vec3(0.20f,0.21f,0.23f),hemi)
            : glm::mix(glm::vec3(0.012f,0.014f,0.018f),glm::vec3(0.042f,0.048f,0.060f),hemi);
        // Key rectangular/octahedral overhead-3/4 softbox + cool fill + rim strip
        const float keyLobe=softboxLobe(dir,keyDir,neutral?0.88f:0.90f,neutral?0.68f:0.74f);
        const float fillLobe=softboxLobe(dir,fillDir,0.82f,0.52f);
        const float rimLobe=softboxLobe(dir,rimDir,0.88f,0.68f);
        const float domeLobe=softboxLobe(dir,topDir,0.92f,0.55f);
        rad+=glm::vec3(1.00f,0.97f,0.92f)*keyLobe*(neutral?2.6f:4.8f);
        rad+=glm::vec3(0.68f,0.80f,1.00f)*fillLobe*(neutral?1.0f:1.25f);
        rad+=glm::vec3(0.84f,0.92f,1.05f)*rimLobe*(neutral?1.2f:2.4f);
        rad+=glm::vec3(0.90f,0.92f,0.96f)*domeLobe*(neutral?0.8f:0.45f);
        const float values[4]={rad.r,rad.g,rad.b,1.0f};
        std::memcpy(mip.Pixels.data()+(size_t(y)*width+x)*16,values,16);
    }
    candidate.Mips.push_back(std::move(mip));output=std::move(candidate);return true;
}
}
bool RHIEnvironmentGeneration::IsValid() const {
    return Radiance&&Irradiance&&Prefilter&&BRDF&&Radiance->IsValid()&&Irradiance->IsValid()&&Prefilter->IsValid()&&BRDF->IsValid();
}
bool RHIEnvironment::SetBakeSettings(const EnvironmentBakeSettings& settings,std::string* error) {
    if(!ValidateEnvironmentBakeSettings(settings,error))return false;
    if(settings!=m_Settings){Clear();m_Settings=settings;}
    return true;
}
void RHIEnvironment::Clear() {
    m_Selected.reset();m_Cache.clear();m_Diagnostic.clear();m_FailedBakeKey.clear();m_FailedBakeDiagnostic.clear();m_SourceExposure=1;
}
bool RHIEnvironment::Fallback(const std::string& request,const std::string& message) {
    // A failed candidate never replaces the selected generation. Retain the
    // newest valid generation from the same request domain and expose the
    // failure through Diagnostic().
    m_Diagnostic=message;
    for(const auto& entry:m_Cache)if(entry->Request==request&&entry->IsValid()&&(!m_Selected||entry->Sequence>m_Selected->Sequence))m_Selected=entry;
    if(m_Selected){m_Selected->Used=++m_Clock;m_Diagnostic+="; retained same-source last-good environment";}
    return true; // An authored ambient fallback is a successful, diagnosed view.
}
bool RHIEnvironment::Prepare(const RenderSkyboxData& sky) {
    m_Selected.reset();m_Diagnostic.clear();m_SourceExposure=1;
    std::erase_if(m_Cache,[](const auto& generation){return !generation->IsValid();});
    if(!sky.Authored||!sky.Enabled)return true;
    if(sky.Type!=0&&sky.Type!=1)return true;
    if(sky.Type==0&&!sky.EnvironmentLighting)return true;
    if(!RHIDevice::Get().CanCreateResources()){m_Diagnostic="ENV_DEVICE: native render owner is unavailable";return false;}
    if(!std::isfinite(sky.Intensity)||sky.Intensity<0||!std::isfinite(sky.Exposure)||sky.Exposure<0||double(sky.Intensity)*sky.Exposure>1e12) {
        m_Diagnostic="ENV_SETTINGS: intensity/exposure must be finite, non-negative and bounded";return true;
    }
    if(sky.Type==0) {
        const std::string request="procedural:"+ProceduralKey(sky);
        const std::string key=request+"|"+SettingsKey(m_Settings);
        for(const auto& generation:m_Cache)if(generation->Key==key) {
            m_Selected=generation;generation->Used=++m_Clock;return true;
        }
        if(key==m_FailedBakeKey)return Fallback(request,m_FailedBakeDiagnostic);
        ProceduralSkySettings procedural;
        procedural.SunDirection=glm::vec3(sky.SunDirection);
        procedural.SunColor=glm::vec3(sky.SunColor);
        procedural.ZenithColor=glm::vec3(sky.ZenithColor);
        procedural.HorizonColor=glm::vec3(sky.HorizonColor);
        procedural.GroundColor=glm::vec3(sky.GroundColor);
        procedural.SunSize=sky.SunSize;procedural.SunGlow=sky.SunGlow;procedural.Turbidity=sky.Turbidity;
        procedural.Intensity=sky.Intensity;procedural.Exposure=sky.Exposure;
        const uint32_t sourceWidth=std::max(32u,m_Settings.EnvironmentSize*2),sourceHeight=std::max(16u,m_Settings.EnvironmentSize);
        DecodedImage image;BakedEnvironment baked;std::string error;++m_BakeCount;
        if(!GenerateProceduralSkyImage(procedural,sourceWidth,sourceHeight,image,&error)||!BakeEnvironment(image,m_Settings,baked,&error)) {
            m_FailedBakeKey=key;m_FailedBakeDiagnostic=error.empty()?"ENV_PROCEDURAL: bake failed":error;return Fallback(request,m_FailedBakeDiagnostic);
        }
        auto candidate=std::make_shared<RHIEnvironmentGeneration>();candidate->Key=key;candidate->Request=request;
        if(!Upload(baked,*candidate)) {m_FailedBakeKey=key;m_FailedBakeDiagnostic="ENV_UPLOAD: native allocation/upload failed";return Fallback(request,m_FailedBakeDiagnostic);}
        ++m_UploadCount;candidate->Used=++m_Clock;candidate->Sequence=++m_Sequence;m_Selected=candidate;m_Cache.push_back(std::move(candidate));
        while(m_Cache.size()>kEnvironmentGenerationCacheLimit) {auto oldest=std::min_element(m_Cache.begin(),m_Cache.end(),[](const auto& a,const auto& b){return a->Used<b->Used;});m_Cache.erase(oldest);}
        return true;
    }
    if(sky.HDRPath.empty()){m_Diagnostic="ENV_SOURCE: empty authored HDR reference; using diffuse ambient";return true;}
    if(sky.HDRPath=="builtin://studio_softbox"||sky.HDRPath=="builtin://studio_neutral") {
        const std::string request="builtin:"+sky.HDRPath;
        const std::string key=request+"|"+SettingsKey(m_Settings);
        for(const auto& generation:m_Cache)if(generation->Key==key) {
            m_Selected=generation;generation->Used=++m_Clock;return true;
        }
        if(key==m_FailedBakeKey)return Fallback(request,m_FailedBakeDiagnostic);
        DecodedImage image;BakedEnvironment baked;std::string error;++m_BakeCount;
        const uint32_t sourceWidth=std::max(32u,m_Settings.EnvironmentSize*2),sourceHeight=std::max(16u,m_Settings.EnvironmentSize);
        if(!GenerateBuiltinStudioHDRImage(sky.HDRPath,sourceWidth,sourceHeight,image)||!BakeEnvironment(image,m_Settings,baked,&error)) {
            m_FailedBakeKey=key;m_FailedBakeDiagnostic=error.empty()?"ENV_BUILTIN_STUDIO: bake failed":error;
            return Fallback(request,m_FailedBakeDiagnostic);
        }
        auto candidate=std::make_shared<RHIEnvironmentGeneration>();candidate->Key=key;candidate->Request=request;
        if(!Upload(baked,*candidate)){m_FailedBakeKey=key;m_FailedBakeDiagnostic="ENV_UPLOAD: native allocation/upload failed";return Fallback(request,m_FailedBakeDiagnostic);}
        ++m_UploadCount;candidate->Used=++m_Clock;candidate->Sequence=++m_Sequence;m_Selected=candidate;m_Cache.push_back(std::move(candidate));
        while(m_Cache.size()>kEnvironmentGenerationCacheLimit){auto oldest=std::min_element(m_Cache.begin(),m_Cache.end(),[](const auto& a,const auto& b){return a->Used<b->Used;});m_Cache.erase(oldest);}
        return true;
    }
    const auto path=FileSystem::ResolveAssetPath(PathFromUtf8(sky.HDRPath));
    std::string request=std::to_string(FileSystem::GetSourceGeneration())+":"+PathToUtf8(path.lexically_normal());
    auto sourcePath=path;
    ImageDecodeOptions options;options.GenerateMips=true;options.MaxResolution=2048;options.FlipVertically=false;options.ForceFloat=true;options.UsageHint=ImageUsageHint::HDR;
    auto extension=PathToUtf8(path.extension());std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char c){return char(std::tolower(c));});
    if(extension==".kiteasset") {
        TextureDescriptor descriptor;
        if(!TextureDescriptor::Deserialize(FileSystem::ReadTextFile(path),descriptor)||descriptor.Type!="CubemapHDR"||descriptor.Source.empty()||
           !std::isfinite(descriptor.Exposure)||descriptor.Exposure<0||double(descriptor.Exposure)*sky.Intensity*sky.Exposure>1e12)
            return Fallback(request,"ENV_DESCRIPTOR: valid CubemapHDR source and exposure required");
        m_SourceExposure=descriptor.Exposure;
        sourcePath=FileSystem::ResolveAssetPath(PathFromUtf8(descriptor.Source));
        request+="|"+PathToUtf8(sourcePath.lexically_normal());
        options.GenerateMips=descriptor.GenerateMips;
        if(descriptor.MaxResolution)options.MaxResolution=std::min(options.MaxResolution,descriptor.MaxResolution);
    }
    // Resolve cooked .kitetex / ImageSource here (preserving descriptor last-good isolation).
    ImageSourceData source;
    if(extension!=".kiteasset" || !TryLoadCookedTexture(path,options,source)) {
        source=LoadImageSource(sourcePath,options);
    }
    if(!source.Image)return Fallback(request,"ENV_SOURCE: "+source.Error);
    if(!source.Image->HDR)return Fallback(request,"ENV_FORMAT: floating-point HDR source required");
    const auto key=request+"|"+source.SourceKey+"|"+std::to_string(source.Revision)+"|"+ImageInterpretationKey(source.Image->Options)+"|"+SettingsKey(m_Settings);
    for(const auto& generation:m_Cache)if(generation->Key==key) {
        m_Selected=generation;generation->Used=++m_Clock;
        if(source.UsedLastGood)m_Diagnostic="ENV_SOURCE_LAST_GOOD: "+source.Error;
        return true;
    }
    if(key==m_FailedBakeKey)return Fallback(request,m_FailedBakeDiagnostic);
    BakedEnvironment baked;std::string error;++m_BakeCount;
    if(!BakeEnvironment(*source.Image,m_Settings,baked,&error)) {
        m_FailedBakeKey=key;m_FailedBakeDiagnostic=error;return Fallback(request,error);
    }
    auto candidate=std::make_shared<RHIEnvironmentGeneration>();candidate->Key=key;candidate->Request=request;
    if(!Upload(baked,*candidate))return Fallback(request,"ENV_UPLOAD: native allocation/upload failed");
    ++m_UploadCount;candidate->Used=++m_Clock;candidate->Sequence=++m_Sequence;
    m_Selected=candidate;m_Cache.push_back(std::move(candidate));
    while(m_Cache.size()>kEnvironmentGenerationCacheLimit) {
        auto oldest=std::min_element(m_Cache.begin(),m_Cache.end(),[](const auto& a,const auto& b){return a->Used<b->Used;});
        m_Cache.erase(oldest);
    }
    if(source.UsedLastGood)m_Diagnostic="ENV_SOURCE_LAST_GOOD: "+source.Error;
    return true;
}
}
