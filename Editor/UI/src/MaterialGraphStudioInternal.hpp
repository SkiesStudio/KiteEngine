#pragma once

#include <Kite/MaterialGraphStudioPanel.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/Path.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/Window.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Kite::MaterialGraphStudioInternal {

    const char* ValueTypeLabel(MaterialValueType type);
    MaterialValueType ValueTypeFromIndex(int idx);
    int IndexFromValueType(MaterialValueType type);
    size_t ValueWidth(MaterialValueType type);
    std::string FormatDefaultSummary(const MaterialValue& val);
    bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle);
    ImU32 HeaderColorForNode(const MaterialGraphNode& node, const MaterialNodeRegistry& registry);
    void CopyBufferSafe(char* dst, size_t dstSize, std::string_view src);
    const char* TargetFormatLabel(RHI::RHIShaderFormat format);

} // namespace Kite::MaterialGraphStudioInternal
