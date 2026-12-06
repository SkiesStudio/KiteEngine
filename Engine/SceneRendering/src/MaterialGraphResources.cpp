#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <algorithm>

namespace Kite {
bool MaterialGraphRuntime::UploadNativeResources(const MaterialGraphDocument& document,
                                                 MaterialGraphReadyGeneration& candidate,
                                                 const MaterialGraphReadyGeneration* previousReady,
                                                 MaterialGraphDiagnostic* error) {
    auto& device=RHI::RHIDevice::Get();
    auto fail=[&](const char* code,const std::string& message,const MaterialHLSLTexture* binding=nullptr) {
        MaterialGraphDiagnostic diag{code,message,document.Source,binding?binding->NodeID:0,"texturePath","Resources"};
        if(std::string_view(code)=="MG_SAMPLER_GPU")diag.Field="sampler";
        if(binding)for(const auto& node:document.Nodes)if(node.ID==binding->NodeID)diag.Source=node.Source;
        if(error)*error=std::move(diag);
        return false;
    };
    for(const auto& image:candidate.Resources.Images) {
        MaterialGraphNativeTexture entry;entry.Symbol=image.Binding.TextureSymbol;entry.Key=image.Key;
        const auto reflected=std::find_if(candidate.Program.BindingPlan.Textures.begin(),candidate.Program.BindingPlan.Textures.end(),[&](const auto& b){return b.ResourceName==entry.Symbol;});
        if(reflected==candidate.Program.BindingPlan.Textures.end())return fail("MG_TEXTURE_BINDING","Missing graph texture binding",&image.Binding);
        entry.Address=reflected->Address;
        entry.SlotName=image.Binding.SlotName;
        entry.IsTextureArray=image.Binding.IsTextureArray;
        if(previousReady && previousReady->DeviceEpoch==candidate.DeviceEpoch)
            for(const auto& previous:previousReady->Textures)if(previous.Key==entry.Key && previous.Texture->IsValid()){entry.Texture=previous.Texture;break;}
        if(!entry.Texture)for(const auto& previous:candidate.Textures)if(previous.Key==entry.Key){entry.Texture=previous.Texture;break;}
        if(!entry.Texture && !image.Source.SourceKey.empty() && image.Source.Image) {
            entry.Texture = ImageTextureCache::GetNative(image.Source);
        }
        if(!entry.Texture && (image.Binding.IsTextureArray || !image.Binding.SlotName.empty()) &&
           (!image.Source.Image || image.Binding.Path.empty())) {
            if (image.Binding.IsTextureArray) {
                entry.Texture = (image.Binding.Fallback == "FlatNormal" || image.Binding.SlotName == "NormalArray")
                    ? RHI::RHIMaterial::GetDefaultFlatNormalTexture2DArray()
                    : RHI::RHIMaterial::GetDefaultWhiteTexture2DArray();
            } else {
                entry.Texture = (image.Binding.Fallback == "FlatNormal" || image.Binding.SlotName == "LayerNormalAtlas")
                    ? RHI::RHIMaterial::GetDefaultFlatNormalTexture()
                    : RHI::RHIMaterial::GetDefaultWhiteTexture();
            }
            if(!entry.Texture || !entry.Texture->IsValid())
                return fail("MG_TEXTURE_GPU","Procedural slot fallback creation failed: "+image.Binding.TextureSymbol,&image.Binding);
        }
        if(!entry.Texture) {
            if(!image.Source.Image)
                return fail("MG_TEXTURE_GPU","Decoded image unavailable: "+image.Binding.Path,&image.Binding);
            const auto& decoded=*image.Source.Image;
            const CookedPixelFormat fmt = decoded.EffectiveFormat();
            RHI::RHITextureDesc description;description.Width=decoded.Mips[0].Width;description.Height=decoded.Mips[0].Height;
            description.MipLevels=static_cast<uint32_t>(decoded.Mips.size());description.Usage=RHI::RHITextureUsage::ShaderResource;
            description.Format=ImageTextureCache::ToRHIFormat(fmt);
            description.DebugName=image.Binding.Path;
            auto texture=std::make_shared<RHI::RHITexture>();
            if(!texture->Init(description))return fail("MG_TEXTURE_GPU","Texture creation failed: "+image.Binding.Path,&image.Binding);
            std::vector<nri::TextureSubresourceUploadDesc> levels;
            for(const auto& mip:decoded.Mips) {
                const uint32_t rowPitch = ComputeRowPitchBytes(fmt, mip.Width);
                const uint64_t slicePitch64 = ComputeSliceSizeBytes(fmt, mip.Width, mip.Height);
                if(rowPitch == 0u || slicePitch64 == 0ull || mip.Pixels.size()>UINT32_MAX || slicePitch64>UINT32_MAX)
                    return fail("MG_TEXTURE_GPU","Texture upload exceeds supported subresource sizes",&image.Binding);
                levels.push_back({mip.Pixels.data(),1,rowPitch,static_cast<uint32_t>(slicePitch64)});
            }
            nri::TextureUploadDesc upload{};upload.texture=texture->GetNative();upload.subresources=levels.data();upload.planes=nri::PlaneBits::COLOR;
            upload.after={nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE,nri::StageBits::ALL};
            if(device.UploadData(&upload,1,nullptr,0)!=nri::Result::SUCCESS)
                return fail("MG_TEXTURE_GPU","Texture upload failed: "+image.Binding.Path,&image.Binding);
            entry.Texture=std::move(texture);
        }
        candidate.Textures.push_back(std::move(entry));
    }
    for(const auto& binding:candidate.Program.BindingPlan.Samplers) {
        const MaterialHLSLTexture* authored=nullptr;
        for(const auto& texture:candidate.Program.Graph.Textures)if(texture.SamplerSymbol==binding.ResourceName){authored=&texture;break;}
        const auto description=MaterialSamplerDescription(binding.Policy);
        if(!description)return fail("MG_SAMPLER_GPU","Graph sampler has no explicit policy: "+binding.ResourceName,authored);
        MaterialGraphNativeSampler entry{binding.ResourceName,binding.Address,binding.Policy,{}};
        if(previousReady && previousReady->DeviceEpoch==candidate.DeviceEpoch)
            for(const auto& previous:previousReady->Samplers)if(previous.Policy==entry.Policy && previous.Sampler->IsValid()){entry.Sampler=previous.Sampler;break;}
        if(!entry.Sampler)for(const auto& previous:candidate.Samplers)if(previous.Policy==entry.Policy){entry.Sampler=previous.Sampler;break;}
        if(!entry.Sampler) {
            auto sampler=std::make_shared<RHI::RHISampler>();
            if(!sampler->Init(*description))return fail("MG_SAMPLER_GPU","Sampler creation failed: "+binding.ResourceName,authored);
            entry.Sampler=std::move(sampler);
        }
        candidate.Samplers.push_back(std::move(entry));
    }
    return true;
}

bool MaterialGraphRuntime::PrepareResources(const MaterialGraphDocument& document,MaterialGraphReadyGeneration& candidate) {
    std::vector<std::string> symbols;
    for(const auto& texture:candidate.Program.BindingPlan.Textures)symbols.push_back(texture.ResourceName);
    const std::span<const std::string> live(symbols);
    if(!MaterialGraphResources::Resolve(document,candidate.Program.Graph,candidate.Resources,&m_Diagnostic,&live))return false;
    return UploadNativeResources(document,candidate,m_Ready.get(),&m_Diagnostic);
}

bool MaterialGraphRuntime::WriteResourceDescriptors(const MaterialGraphReadyGeneration& generation,RHI::RHIDescriptorPool& pool,
                                                    std::span<nri::DescriptorSet*> sets) {
    const auto& device=RHI::RHIDevice::Get();
    if(!device.CanCreateResources() || generation.DeviceEpoch!=device.GetEpoch() || !generation.Native ||
       !pool.IsValid() || sets.size()!=generation.Native->LayoutDescription.DescriptorSets.size())return false;
    for(size_t setIndex=0;setIndex<sets.size();++setIndex) {
        if(!sets[setIndex])return false;
        const auto& set=generation.Native->LayoutDescription.DescriptorSets[setIndex];
        for(size_t rangeIndex=0;rangeIndex<set.Ranges.size();++rangeIndex) {
            const auto& range=set.Ranges[rangeIndex];const ShaderAddress address{set.RegisterSpace,range.baseRegisterIndex};
            if(range.descriptorType==nri::DescriptorType::CONSTANT_BUFFER)continue;
            const auto reflected=std::find_if(generation.Program.Reflection.Resources.begin(),
                generation.Program.Reflection.Resources.end(),[&](const auto& resource) {
                    return resource.Space==address.RegisterSpace && resource.BindPoint==address.RegisterIndex &&
                        ((range.descriptorType==nri::DescriptorType::TEXTURE && resource.Type==RHI::RHIResourceType::Texture) ||
                         (range.descriptorType==nri::DescriptorType::SAMPLER && resource.Type==RHI::RHIResourceType::Sampler));
                });
            if(reflected!=generation.Program.Reflection.Resources.end() && IsMaterialSurfaceEngineResource(*reflected))continue;
            nri::Descriptor* descriptor=nullptr;
            if(range.descriptorType==nri::DescriptorType::TEXTURE)
                for(const auto& texture:generation.Textures)if(texture.Address==address && texture.Texture->IsValid())descriptor=texture.Texture->GetSRV();
            if(range.descriptorType==nri::DescriptorType::SAMPLER)
                for(const auto& sampler:generation.Samplers)if(sampler.Address==address && sampler.Sampler->IsValid())descriptor=sampler.Sampler->GetNative();
            if(!descriptor || range.descriptorNum!=1 || !pool.UpdateTexture(sets[setIndex],static_cast<uint32_t>(rangeIndex),0,descriptor))return false;
        }
    }
    return true;
}
}
