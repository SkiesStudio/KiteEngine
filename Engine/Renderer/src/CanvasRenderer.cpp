#include <Axle/CanvasRenderer.hpp>
#include <Axle/ImageTextureCache.hpp>
#include <Axle/RuntimeRenderTargetRegistry.hpp>
#include <Axle/Shader.hpp>
#include <Axle/Window.hpp>
#include <Axle/RHI/RHIDescriptorRing.hpp>
#include <Axle/RHI/RHIFrameContext.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/Log.hpp>
#include "CanvasShaderSource.hpp"
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>

namespace Axle {
    using namespace RHI;
    struct CanvasRenderer::Storage {
        uint64_t Epoch = 0; void* Context = nullptr;
        RHIFrameContext Frame;
        RHIPipelineLayout Layout;
        RHISampler Sampler;
        RHIShaderBytecode VS, PS;
        RHIBuffer Vertices, Indices;
        RHIDescriptorRing DescriptorRing;
        std::vector<std::shared_ptr<RHITexture>> Images;
        std::unique_ptr<Shader> GLShader;
        GLuint VAO=0, VBO=0, IBO=0;
        ~Storage() {
            if (Context && Window::HasActiveContext() && glfwGetCurrentContext()==Context) {
                if (VAO) glDeleteVertexArrays(1,&VAO);
                if (VBO) glDeleteBuffers(1,&VBO);
                if (IBO) glDeleteBuffers(1,&IBO);
            }
        }
        bool InitNative() {
            auto& device=RHIDevice::Get(); Epoch=device.GetEpoch();
            if (!Frame.Init() || !Sampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) return false;
            nri::RootDescriptorDesc root{}; root.registerIndex=0; root.descriptorType=nri::DescriptorType::CONSTANT_BUFFER; root.shaderStages=nri::StageBits::VERTEX_SHADER;
            nri::DescriptorRangeDesc range{}; range.baseRegisterIndex=0; range.descriptorNum=1;
            range.descriptorType=nri::DescriptorType::TEXTURE; range.shaderStages=nri::StageBits::FRAGMENT_SHADER;
            nri::DescriptorSetDesc set{}; set.registerSpace=1; set.ranges=&range; set.rangeNum=1;
            nri::RootSamplerDesc sampler{}; sampler.registerIndex=0; sampler.shaderStages=nri::StageBits::FRAGMENT_SHADER;
            sampler.desc=RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge).ToNRIDesc();
            // Root samplers share root register space 0; texture set remains space1.
            nri::PipelineLayoutDesc desc{}; desc.rootDescriptors=&root; desc.rootDescriptorNum=1;
            desc.descriptorSets=&set; desc.descriptorSetNum=1; desc.rootSamplers=&sampler; desc.rootSamplerNum=1;
            desc.shaderStages=nri::StageBits::VERTEX_SHADER|nri::StageBits::FRAGMENT_SHADER;
            if (!Layout.Init(desc)) return false;
            RHIShaderCompileDesc shader; shader.Source=CanvasShaders::HLSL;
            shader.Format=device.GetBackend()==RHIType::Vulkan?RHIShaderFormat::SPIRV:RHIShaderFormat::DXIL;
            shader.Stage=RHIShaderStage::Vertex; shader.EntryPoint="VSMain";
            auto vertex=RHIShaderCompiler::Get().Compile(shader); if(!vertex.Success)return false; VS=std::move(vertex.Bytecode);
            shader.Stage=RHIShaderStage::Fragment; shader.EntryPoint="PSMain";
            auto pixel=RHIShaderCompiler::Get().Compile(shader); if(!pixel.Success)return false; PS=std::move(pixel.Bytecode);
            return true;
        }
    };
    CanvasRenderer::CanvasRenderer() = default;
    CanvasRenderer::~CanvasRenderer() = default;
    struct ClipRect { float X, Y, Width, Height; };
    static ClipRect Clip(const glm::vec4& rect, uint32_t width, uint32_t height) {
        const float x0=std::clamp(rect.x,0.0f,float(width)), y0=std::clamp(rect.y,0.0f,float(height));
        const float x1=std::clamp(rect.x+rect.z,0.0f,float(width)), y1=std::clamp(rect.y+rect.w,0.0f,float(height));
        return {x0,y0,std::max(0.0f,x1-x0),std::max(0.0f,y1-y0)};
    }
    CanvasSubmission CanvasRenderer::Submit(const CanvasDrawData& canvas, RHITexture* target) {
        const auto extent=canvas.Extent;
        if (extent.x<=0 || extent.y<=0 || extent.x>65535 || extent.y>65535 || !std::isfinite(extent.x) || !std::isfinite(extent.y)) return {};
        const auto width=static_cast<uint32_t>(extent.x), height=static_cast<uint32_t>(extent.y);
        const auto& vertices=canvas.Vertices; const auto& indices=canvas.Indices;
        const auto quads=canvas.Clips.size();
        if(indices.size()!=quads*6||vertices.size()!=quads*4)return {};
        if(!quads && !canvas.ClearTarget)return {true,0};
        auto& device=RHIDevice::Get();
        if (device.IsNativeReady()) {
            if (!device.CanSubmit() || !target || !target->IsValid() || !target->GetRTV() || target->GetWidth()!=width || target->GetHeight()!=height) return {};
            if (!m_Storage || m_Storage->Epoch!=device.GetEpoch()) {
                auto candidate=std::make_unique<Storage>(); if(!candidate->InitNative())return {}; m_Storage=std::move(candidate);
            }
            auto& state=*m_Storage;
            if (!state.Frame.Begin()) return {};
            bool submitted=false;
            auto cleanup=std::unique_ptr<Storage,std::function<void(Storage*)>>(&state,[&](auto*){if(!submitted)state.Frame.Abandon();});

            std::vector<nri::DescriptorSet*> sets;
            RHIDescriptorPool* descriptorPool = nullptr;
            if (quads > 0) {
                const uint64_t vertexBytes = vertices.size() * sizeof(CanvasVertex);
                const uint64_t indexBytes = indices.size() * sizeof(uint32_t);
                if (!state.Vertices.IsValid() || state.Vertices.GetSize() < vertexBytes) {
                    const uint64_t allocBytes = std::max<uint64_t>(vertexBytes, 256ull * sizeof(CanvasVertex));
                    if (!state.Vertices.Init(RHIBufferDesc::Vertex(allocBytes, RHIMemoryLocation::HostUpload, "Canvas vertices"), nullptr)) return {};
                }
                if (!state.Vertices.UpdateData(vertices.data(), vertexBytes, 0)) return {};

                if (!state.Indices.IsValid() || state.Indices.GetSize() < indexBytes) {
                    const uint64_t allocBytes = std::max<uint64_t>(indexBytes, 256ull * 6ull * sizeof(uint32_t));
                    if (!state.Indices.Init(RHIBufferDesc::Index(allocBytes, RHIMemoryLocation::HostUpload, "Canvas indices"), nullptr)) return {};
                }
                if (!state.Indices.UpdateData(indices.data(), indexBytes, 0)) return {};

                const uint32_t minQuadCapacity = std::max<uint32_t>(256u, static_cast<uint32_t>(quads));
                if (!state.DescriptorRing.IsValid()) {
                    RHIDescriptorRingDesc ringDesc{};
                    ringDesc.PoolDesc.MaxDescriptorSets = minQuadCapacity;
                    ringDesc.PoolDesc.MaxTextures = minQuadCapacity;
                    ringDesc.PoolDesc.MaxSamplers = 0;
                    ringDesc.MinSlots = 3;
                    ringDesc.MaxSlots = 8;
                    ringDesc.LinearResetOnAcquire = true;
                    ringDesc.DebugName = "CanvasDescriptorRing";
                    if (!state.DescriptorRing.Init(ringDesc)) return {};
                } else if (!state.DescriptorRing.EnsureActiveCapacity(minQuadCapacity, minQuadCapacity)) {
                    return {};
                }
                if (!state.DescriptorRing.EnsureIdleSlot(false)) return {};
                descriptorPool = state.DescriptorRing.GetActivePool();
                if (!descriptorPool || !descriptorPool->IsValid()) return {};
                state.Images.clear(); state.Images.push_back(RHIMaterial::GetDefaultWhiteTexture());
                for (const auto& source:canvas.Images) { auto image=ImageTextureCache::GetNative(source); if(!image)return {}; state.Images.push_back(std::move(image)); }
                std::vector<std::shared_ptr<RHITexture>> runtimeImages;
                runtimeImages.reserve(canvas.RuntimeTargets.size());
                for (const auto& rtId : canvas.RuntimeTargets) {
                    auto rt = RuntimeRenderTargetRegistry::Get().FindNativeColor(rtId);
                    if (!rt || !rt->IsValid() || rt.get() == target) {
                        runtimeImages.push_back(RHIMaterial::GetDefaultWhiteTexture());
                    } else {
                        state.Images.push_back(rt);
                        runtimeImages.push_back(std::move(rt));
                    }
                }
                for(size_t q=0;q<quads;++q) {
                    const auto index=vertices[q*4].TextureIndex;
                    RHITexture* boundTex = nullptr;
                    if (index & kCanvasRuntimeTargetFlag) {
                        const uint32_t rtIdx = index & ~kCanvasRuntimeTargetFlag;
                        if (rtIdx >= runtimeImages.size() || !runtimeImages[rtIdx]) return {};
                        boundTex = runtimeImages[rtIdx].get();
                    } else {
                        if (index >= state.Images.size() || !state.Images[index]) return {};
                        boundTex = state.Images[index].get();
                    }
                    auto* set=descriptorPool->AllocateDescriptorSet(state.Layout,0);
                    if(!set || !descriptorPool->UpdateTextureRange(set,0,0,{boundTex->GetSRV()}))return {};
                    sets.push_back(set);
                }
            }

            auto& commands=*state.Frame.GetCommands();
            commands.TransitionTexture(
                target->GetNative(),
                canvas.ClearTarget ? RHIResourceLayout::Undefined : RHIResourceLayout::ShaderResource,
                RHIResourceLayout::ColorAttachment);

            nri::AttachmentDesc color{};
            color.descriptor = target->GetRTV();
            color.loadOp = canvas.ClearTarget ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
            color.storeOp = nri::StoreOp::STORE;
            if (canvas.ClearTarget) {
                color.clearValue.color.f = { canvas.ClearColor.r, canvas.ClearColor.g, canvas.ClearColor.b, canvas.ClearColor.a };
            }
            nri::RenderingDesc rendering{}; rendering.colors=&color; rendering.colorNum=1;

            uint32_t draws=0;
            if (quads > 0) {
                auto constants=glm::vec4(width,height,0.0f,0);
                auto uniform=state.Frame.WriteUniform(&constants,sizeof(constants)); if(!uniform.Descriptor)return {};
                RHIGraphicsPipelineDesc pipeline; pipeline.Layout=&state.Layout; pipeline.Shaders={state.VS,state.PS};
                pipeline.Rasterizer.CullMode=nri::CullMode::NONE; pipeline.DepthStencil.DepthTestEnable=false; pipeline.DepthStencil.DepthWriteEnable=false;
                pipeline.DepthStencil.DepthStencilFormat=nri::Format::UNKNOWN;
                pipeline.ColorAttachmentFormats={ToNRIFormat(target->GetFormat())}; pipeline.ColorAttachments={RHIBlendAttachmentDesc::AlphaBlend()};
                pipeline.VertexInput.Streams={{0,sizeof(CanvasVertex),nri::VertexStreamStepRate::PER_VERTEX}};
                pipeline.VertexInput.Attributes={{"POSITION",0,0,0,nri::Format::RG32_SFLOAT,0},{"TEXCOORD",0,1,8,nri::Format::RG32_SFLOAT,0},
                    {"COLOR",0,2,16,nri::Format::RGBA32_SFLOAT,0},{"COLOR",1,3,32,nri::Format::RGBA32_SFLOAT,0},
                    {"TEXCOORD",1,4,48,nri::Format::RG32_SFLOAT,0},{"RADIUS",0,5,56,nri::Format::R32_SFLOAT,0},
                    {"BORDER",0,6,60,nri::Format::R32_SFLOAT,0},{"ANGLERANGE",0,7,64,nri::Format::RG32_SFLOAT,0},
                    {"TEXINDEX",0,8,72,nri::Format::R32_UINT,0},{"PRIMTYPE",0,9,76,nri::Format::R32_UINT,0}};
                auto* native=RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(pipeline); if(!native)return {};
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS,state.Layout); commands.SetPipeline(native);
                descriptorPool->Bind(commands.GetNative()); commands.SetRootDescriptor(0,uniform.Descriptor);
                commands.SetVertexBuffer(0,state.Vertices,0,sizeof(CanvasVertex)); commands.SetIndexBuffer(state.Indices,0,nri::IndexType::UINT32);
                commands.BeginRendering(rendering); commands.SetViewport({0,0,float(width),float(height),0,1});
                for(size_t q=0;q<quads;++q) {
                    auto clip=Clip(canvas.Clips[q],width,height); if(clip.Width<=0 || clip.Height<=0)continue;
                    commands.SetScissor({static_cast<int16_t>(clip.X),static_cast<int16_t>(clip.Y),static_cast<uint16_t>(clip.Width),static_cast<uint16_t>(clip.Height)});
                    RHIDescriptorPool::BindDescriptorSet(commands.GetNative(),0,sets[q]);
                    commands.DrawIndexed(6,1,static_cast<uint32_t>(q*6),0,0); ++draws;
                }
                commands.EndRendering();
            } else {
                commands.BeginRendering(rendering);
                commands.EndRendering();
            }
            commands.TransitionTexture(target->GetNative(),RHIResourceLayout::ColorAttachment,RHIResourceLayout::ShaderResource);
            if(!state.Frame.End() || !state.Frame.Submit())return {};
            if (quads > 0) state.DescriptorRing.StampActiveCompletion(state.Frame.GetCompletion());
            submitted=true; return {true,draws};
        }
        if (!Window::HasActiveContext() || target) return {};
        struct RestoreGL {
            GLint VAO=0, Program=0, ArrayBuffer=0, ActiveTexture=0, Texture0=0, ActiveTexture2D=0, Sampler0=0;
            GLint Viewport[4]{}, Scissor[4]{}, SrcRGB=0,DstRGB=0,SrcAlpha=0,DstAlpha=0,EqRGB=0,EqAlpha=0;
            GLfloat ClearColor[4]{};
            GLboolean ColorMask[4]{};
            bool Depth,Blend,ScissorEnabled,Cull,Stencil,SRGB;
            RestoreGL() {
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&VAO);glGetIntegerv(GL_CURRENT_PROGRAM,&Program);
                glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&ArrayBuffer);glGetIntegerv(GL_ACTIVE_TEXTURE,&ActiveTexture);
                glGetIntegerv(GL_TEXTURE_BINDING_2D,&ActiveTexture2D);
                glActiveTexture(GL_TEXTURE0);glGetIntegerv(GL_TEXTURE_BINDING_2D,&Texture0);glGetIntegeri_v(GL_SAMPLER_BINDING,0,&Sampler0);
                glActiveTexture(ActiveTexture);glGetIntegerv(GL_VIEWPORT,Viewport);glGetIntegerv(GL_SCISSOR_BOX,Scissor);
                glGetIntegerv(GL_BLEND_SRC_RGB,&SrcRGB);glGetIntegerv(GL_BLEND_DST_RGB,&DstRGB);
                glGetIntegerv(GL_BLEND_SRC_ALPHA,&SrcAlpha);glGetIntegerv(GL_BLEND_DST_ALPHA,&DstAlpha);
                glGetIntegerv(GL_BLEND_EQUATION_RGB,&EqRGB);glGetIntegerv(GL_BLEND_EQUATION_ALPHA,&EqAlpha);
                glGetFloatv(GL_COLOR_CLEAR_VALUE,ClearColor);
                glGetBooleanv(GL_COLOR_WRITEMASK,ColorMask);
                Depth=glIsEnabled(GL_DEPTH_TEST);Blend=glIsEnabled(GL_BLEND);ScissorEnabled=glIsEnabled(GL_SCISSOR_TEST);
                Cull=glIsEnabled(GL_CULL_FACE);Stencil=glIsEnabled(GL_STENCIL_TEST);SRGB=glIsEnabled(GL_FRAMEBUFFER_SRGB);
            }
            ~RestoreGL() {
                glBindVertexArray(VAO);glUseProgram(Program);glBindBuffer(GL_ARRAY_BUFFER,ArrayBuffer);
                glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,Texture0);glBindSampler(0,Sampler0);glActiveTexture(ActiveTexture);
                glBindTexture(GL_TEXTURE_2D,ActiveTexture2D);
                glViewport(Viewport[0],Viewport[1],Viewport[2],Viewport[3]);glScissor(Scissor[0],Scissor[1],Scissor[2],Scissor[3]);
                glBlendFuncSeparate(SrcRGB,DstRGB,SrcAlpha,DstAlpha);glBlendEquationSeparate(EqRGB,EqAlpha);
                glClearColor(ClearColor[0],ClearColor[1],ClearColor[2],ClearColor[3]);
                glColorMask(ColorMask[0],ColorMask[1],ColorMask[2],ColorMask[3]);
                auto restore=[](GLenum flag,bool enabled){if(enabled)glEnable(flag);else glDisable(flag);};
                restore(GL_DEPTH_TEST,Depth);restore(GL_BLEND,Blend);restore(GL_SCISSOR_TEST,ScissorEnabled);
                restore(GL_CULL_FACE,Cull);restore(GL_STENCIL_TEST,Stencil);restore(GL_FRAMEBUFFER_SRGB,SRGB);
            }
        } restore;
        if (canvas.ClearTarget) {
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
            glClearColor(canvas.ClearColor.r,canvas.ClearColor.g,canvas.ClearColor.b,canvas.ClearColor.a);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        if (!quads) return {true,0};
        auto* context=glfwGetCurrentContext();
        if (!m_Storage || m_Storage->Context!=context) {
            auto candidate=std::make_unique<Storage>(); candidate->Context=context;
            candidate->GLShader=std::make_unique<Shader>(CanvasShaders::Vertex,CanvasShaders::Fragment);
            if(!candidate->GLShader->GetRendererID())return {};
            glCreateVertexArrays(1,&candidate->VAO); glCreateBuffers(1,&candidate->VBO); glCreateBuffers(1,&candidate->IBO);
            m_Storage=std::move(candidate);
        }
        auto& state=*m_Storage;
        std::vector<std::shared_ptr<Texture2D>> images{Texture2D::GetWhiteTexture()};
        TextureSpecification specification; specification.FlipVertically=false; specification.GenerateMipmaps=false;
        for(const auto& source:canvas.Images){auto image=ImageTextureCache::GetGL(source,specification);if(!image)return {};images.push_back(std::move(image));}
        std::vector<u32> runtimeGLIds;
        runtimeGLIds.reserve(canvas.RuntimeTargets.size());
        for (const auto& rtId : canvas.RuntimeTargets) {
            const u32 glId = RuntimeRenderTargetRegistry::Get().FindGLColorRendererID(rtId);
            runtimeGLIds.push_back(glId ? glId : Texture2D::GetWhiteTexture()->GetRendererID());
        }
        glBindVertexArray(state.VAO); glBindBuffer(GL_ARRAY_BUFFER,state.VBO); glBufferData(GL_ARRAY_BUFFER,vertices.size()*sizeof(CanvasVertex),vertices.data(),GL_STREAM_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,state.IBO); glBufferData(GL_ELEMENT_ARRAY_BUFFER,indices.size()*4,indices.data(),GL_STREAM_DRAW);
        const GLint sizes[]={2,2,4,4,2,1,1,2,1,1}; const size_t offsets[]={0,8,16,32,48,56,60,64,72,76};
        for(GLuint a=0;a<10;++a){glEnableVertexAttribArray(a);if(a>=8)glVertexAttribIPointer(a,1,GL_UNSIGNED_INT,sizeof(CanvasVertex),reinterpret_cast<void*>(offsets[a]));
            else glVertexAttribPointer(a,sizes[a],GL_FLOAT,GL_FALSE,sizeof(CanvasVertex),reinterpret_cast<void*>(offsets[a]));}
        state.GLShader->Bind(); state.GLShader->SetFloat2("viewport",extent); state.GLShader->SetInt("image",0);
        glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glEnable(GL_BLEND); glEnable(GL_SCISSOR_TEST);
        glDisable(GL_STENCIL_TEST);glDisable(GL_FRAMEBUFFER_SRGB);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        glBindSampler(0,0);glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA); glViewport(0,0,width,height);
        uint32_t draws=0;
        for(size_t q=0;q<quads;++q){auto clip=Clip(canvas.Clips[q],width,height);if(clip.Width<=0||clip.Height<=0)continue;
            const auto index=vertices[q*4].TextureIndex;
            if (index & kCanvasRuntimeTargetFlag) {
                const uint32_t rtIdx = index & ~kCanvasRuntimeTargetFlag;
                if (rtIdx >= runtimeGLIds.size()) continue;
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, runtimeGLIds[rtIdx]);
            } else {
                if (index >= images.size()) continue;
                images[index]->Bind(0);
            }
            glScissor(static_cast<int>(clip.X),static_cast<int>(height-clip.Y-clip.Height),static_cast<int>(clip.Width),static_cast<int>(clip.Height));
            glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_INT,reinterpret_cast<void*>(q*6*sizeof(uint32_t)));++draws;}
        return {true,draws};
    }
}
