#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {
    namespace RHI { class RHICommandBuffer; }

    class IRenderGraphPassObserver {
    public:
        virtual ~IRenderGraphPassObserver() = default;
        virtual void OnPassBegin(std::string_view passName, const RHI::RHICommandBuffer& commands) = 0;
        virtual void OnPassEnd(std::string_view passName, const RHI::RHICommandBuffer& commands) = 0;
    };

    // A sequential, whole-texture graph. Resources are borrowed, never allocated
    // here; recording pins their exact generations until queue completion. The
    // command journal owns first-use/native state across views and submissions.
    class RenderGraph {
    public:
        RenderGraph() = default;
        RenderGraph(const RenderGraph&) = delete;
        RenderGraph& operator=(const RenderGraph&) = delete;
        KITE_API ~RenderGraph();
        KITE_API void Reset();
        using Resource = uint32_t;
        enum class Access { Read, Write, ReadWrite };
        enum class Load { None, Load, Clear, Discard };
        enum class Store { Preserve, Discard };
        struct Use {
            Resource Texture;
            RHI::RHIResourceLayout Layout;
            Access Mode = Access::Read;
            Load LoadOp = Load::None;
            Store StoreOp = Store::Preserve;
        };

        KITE_API Resource Import(std::string name, nri::Texture* texture, bool contentsDefined = false);
        KITE_API void AddPass(std::string name, std::vector<Use> uses,
                              std::vector<std::string> dependencies = {});
        // Prepare may add exact immutable external inputs before Compile. Record
        // only consumes them; binding never expands the declared resource set.
        void SetBackendPolicy(const RenderBackendPolicy* policy) { m_BackendPolicy = policy; }
        bool RequirePassFeatures(std::string_view pass, std::vector<BackendFeature> features);
        bool DeclareRead(std::string_view pass, const void* alias);
        bool DeclareBuffer(std::string_view pass, RHI::RHIResourceLease buffer,
            RHI::RHIAccess access, Access mode = Access::Read, bool contentsDefined = true,
            std::string resourceName = {});
        // When strictPhysicalResources is true, every resource used by a pass
        // must already have a native texture and live generation lease.
        KITE_API bool Compile(bool strictPhysicalResources = false, bool validateBindings = true);
        KITE_API bool BeginPass(std::string_view name, RHI::RHICommandBuffer& commands);
        void SetPassObserver(IRenderGraphPassObserver* observer) { m_PassObserver = observer; }
        // Validate and retain a descriptor's actual transitive inputs against
        // the compiled pass. This never adds inputs or injects a late barrier.
        bool DeclareDescriptorRead(const void* descriptor, RHI::RHICommandBuffer& commands);
        using PrePassAliasHook = std::function<bool(std::string_view passName,
                                                    const std::vector<nri::Texture*>& textures,
                                                    const std::vector<RHI::RHIResourceLayout>& layouts,
                                                    RHI::RHICommandBuffer& commands)>;
        void SetPrePassAliasHook(PrePassAliasHook hook) { m_PrePassAliasHook = std::move(hook); }
        KITE_API void EndRecording();
        bool IsComplete() const { return m_Compiled && m_NextPass == m_Passes.size(); }
        const std::string& GetError() const { return m_Error; }
        const std::vector<uint32_t>& GetDependencies(uint32_t pass) const { return m_Passes.at(pass).Dependencies; }

    private:
        struct Texture { std::string Name; nri::Texture* Native; bool Defined; RHI::RHIResourceLease Lease; };
        struct Pass {
            std::string Name;
            std::vector<Use> Uses;
            std::vector<std::string> Required;
            std::vector<uint32_t> Dependencies;
            struct BufferUse {
                RHI::RHIResourceLease Lease;
                RHI::RHIAccess Access;
                RenderGraph::Access Mode;
                bool Defined;
                std::string Name;
            };
            std::vector<BufferUse> Buffers;
            std::vector<BackendFeature> RequiredFeatures;
        };
        bool Validate(const RHI::RHIResourceAccess& access);
        bool Fail(std::string error);
        const RenderBackendPolicy* m_BackendPolicy = nullptr;
        std::vector<Texture> m_Textures;
        std::vector<Pass> m_Passes;
        PrePassAliasHook m_PrePassAliasHook;
        IRenderGraphPassObserver* m_PassObserver = nullptr;
        const RHI::RHICommandBuffer* m_ActiveCommands = nullptr;
        bool m_PassOpen = false;
        std::string m_Error;
        size_t m_NextPass = 0;
        bool m_Compiled = false;
        bool m_Sealed = false;
        bool m_ValidateBindings = true;
        const void* m_Commands = nullptr;
        RHI::RHIResourceLease m_CommandLease;
        size_t m_ActivePass = 0;
    };
}
