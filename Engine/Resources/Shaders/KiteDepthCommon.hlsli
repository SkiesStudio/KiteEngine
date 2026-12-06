#ifndef KITE_DEPTH_COMMON_HLSLI
#define KITE_DEPTH_COMMON_HLSLI

#define KITE_REVERSED_Z 1

static const float KiteNearDepth       = 1.0f;
static const float KiteFarDepth        = 0.0f;
static const float KiteShadowNearDepth = 0.0f;
static const float KiteShadowFarDepth  = 1.0f;

inline bool KiteDepthCloser(float a, float b)        { return a > b; }
inline bool KiteDepthCloserOrEqual(float a, float b) { return a >= b; }
inline bool KiteIsSkyDepth(float rawDepth)           { return rawDepth <= 1e-6f; }
inline bool KiteIsValidSceneDepth(float rawDepth)    { return isfinite(rawDepth) && rawDepth > 1e-6f && rawDepth <= 1.0f; }

// Linearizes a [0, 1] NDC depth sample into positive camera-space distance using
// the active RH ZO projection matrix. Supports both Standard-Z ([0,1]) and
// Reversed-Z ([1,0], finite or infinite far) uniformly without shader branching
// changes across M36B Reversed-Z adoption, plus orthographic fallback.
float KiteLinearizeSceneDepth(float rawDepth, float4x4 projMatrix) {
    if (abs(projMatrix[3][2]) > 1e-4) {
        float denom = rawDepth + projMatrix[2][2];
        float safeDenom = (abs(denom) < 1e-6) ? (denom < 0.0 ? -1e-6 : 1e-6) : denom;
        return max(0.0, projMatrix[2][3] / safeDenom);
    }
    float orthoScale = (abs(projMatrix[2][2]) > 1e-6) ? projMatrix[2][2] : -1.0;
    return max(0.0, abs((rawDepth - projMatrix[2][3]) / orthoScale));
}

float KiteLinearizeSceneDepthFromNearFar(float rawDepth, float nearPlane, float farPlane, bool reversedZ) {
    float n = max(nearPlane, 1e-5);
    float f = max(farPlane, n + 1e-4);
    float d = reversedZ ? (1.0 - saturate(rawDepth)) : saturate(rawDepth);
    float denom = max(f - d * (f - n), 1e-5);
    return (n * f) / denom;
}

#endif // KITE_DEPTH_COMMON_HLSLI
