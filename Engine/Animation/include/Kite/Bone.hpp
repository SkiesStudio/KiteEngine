#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <string>
#include <vector>

namespace Kite {

    struct BoneTransform;

    struct Bone {
        int ID = -1;                          // Index in Skeleton::Bones array
        std::string Name;                     // Bone identifier (e.g. "Root", "Spine", "Head")
        int ParentID = -1;                    // Parent bone index (-1 = root)
        glm::mat4 LocalTransform{ 1.0f };     // Local bind pose relative to parent
        glm::mat4 InverseBindMatrix{ 1.0f };  // Maps vertex from model space into bone space
        bool HasExplicitBindTRS = false;
        glm::vec3 BindTranslation{0}, BindScale{1};
        glm::quat BindRotation{1,0,0,0};
        KITE_API bool GetBindTransform(BoneTransform& out) const;
        std::vector<int> Children;            // Child bone indices in Skeleton
    };

    struct JointLocalBounds {
        glm::vec3 Min{ 0.0f };
        glm::vec3 Max{ 0.0f };
        bool Valid = false;

        bool operator==(const JointLocalBounds& other) const = default;
    };

}
