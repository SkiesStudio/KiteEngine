#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptModule.hpp>
#include <Kite/Components.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/Input.hpp>
#include <stdexcept>
#ifndef REVIEW_GENERATION
#define REVIEW_GENERATION 1
#endif
namespace {
    void (*sink)(int, int) = nullptr;
    class ReviewScript final : public Kite::ScriptableEntity {
    public:
        float Value = 1.0f;
        bool CrossDLLTransformVerified = false;
        void OnCreate() override {
            // Register a DLL-owned UI callback to verify pre-FreeLibrary teardown
            RegisterUIAction("Review.Ping", [this]() { Value += 10.0f; });
            // Verify cross-DLL entt component lookup across Host <-> DLL boundary
            if (HasComponent<Kite::TransformComponent>() && HasComponent<Kite::ScriptStackComponent>()) {
                CrossDLLTransformVerified = true;
            }
        }
        ~ReviewScript() override { if (sink) sink(2, REVIEW_GENERATION); }
        void OnDestroy() override { if (sink) sink(1, REVIEW_GENERATION); }
        void OnFixedUpdate(Kite::Timestep) override {
            if (Kite::Input::IsKeyPressed(Kite::KeyCode::W)) {
                Value += 1.0f;
                if (HasComponent<Kite::TransformComponent>()) {
                    GetComponent<Kite::TransformComponent>().Translation.x += 1.0f;
                }
            }
        }
    };
    Kite::ScriptableEntity* Create() {
#ifdef REVIEW_THROW_BIND
        throw std::runtime_error("Deliberate candidate bind failure");
#else
        return new ReviewScript;
#endif
    }
    void Destroy(Kite::ScriptableEntity* instance) { delete instance; }
}
extern "C" {
    KITE_SCRIPT_API uint32_t Kite_GetScriptABIVersion() {
#ifdef REVIEW_BAD_ABI
        return 0;
#else
        return Kite::KITE_SCRIPT_ABI_VERSION;
#endif
    }
    KITE_SCRIPT_API uint64_t Kite_GetScriptBuildIdentity() {
#ifdef REVIEW_BAD_BUILD
        return Kite::KITE_SCRIPT_BUILD_ID ^ (uint64_t(1) << 48);
#else
        return Kite::KITE_SCRIPT_BUILD_ID;
#endif
    }
    KITE_SCRIPT_API uint32_t Kite_GetScriptCount() { return 1; }
#ifndef REVIEW_BAD_EXPORTS
    KITE_SCRIPT_API void Kite_InitializeScripts(Kite::ScriptRegisterCallback callback) {
        Kite::ScriptMetadata metadata;
        metadata.Name = "ReviewScript";
        metadata.Factory = Create;
        metadata.Destroyer = Destroy;
#ifdef REVIEW_BAD_METADATA
        metadata.Destroyer = nullptr;
#endif
        Kite::ScriptFieldRegistry fields;
        fields.AddField("Value", &ReviewScript::Value);
        fields.AddField("CrossDLLTransformVerified", &ReviewScript::CrossDLLTransformVerified);
        metadata.Fields = fields.GetFields();
        callback("ReviewScript", &metadata);
    }
#endif
    KITE_SCRIPT_API void Kite_ShutdownScripts() {}
    KITE_SCRIPT_API void Kite_SetInputContext(void* context) { Kite::Input::SetInputContext(static_cast<const Kite::InputContext*>(context)); }
    KITE_SCRIPT_API void KiteReview_SetSink(void (*callback)(int, int)) { sink = callback; }
}
