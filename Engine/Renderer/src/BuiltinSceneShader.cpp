#include <Kite/BuiltinSceneShader.hpp>
#include "SceneShaderSource.hpp"
namespace Kite {
    std::string_view GetBuiltinSceneVertexShader(){return BuiltinSceneSource::Vertex;}
    std::string_view GetBuiltinSceneFragmentShader(){return BuiltinSceneSource::Fragment;}
}
