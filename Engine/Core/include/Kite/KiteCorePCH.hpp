#pragma once

// Level 0 Hazel-style core precompiled header: standard library, glm, and spdlog only.
// Never add OS/platform/graphics-API headers (Windows.h, glad, GLFW, NRI, Vulkan, ImGui).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <Kite/Export.hpp>
#include <spdlog/fmt/fmt.h>
