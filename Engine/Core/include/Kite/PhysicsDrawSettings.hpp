#pragma once

namespace Kite {
    struct PhysicsDrawSettings {
        bool DrawShapes = true;
        bool DrawWireframe = true;
        bool DrawBoundingBoxes = false;
        bool DrawVelocity = false;
        bool DrawCenterOfMass = false;
        bool DrawConstraints = true;
        bool DrawConstraintLimits = true;
        bool DrawWorldTransforms = false;
        bool DrawSleepState = false;
        bool DrawMaterialColors = false;
        bool DrawContacts = true;
        bool DrawQueryDebug = true;
        bool DrawCollidersSelectedOnly = false;
    };

}
