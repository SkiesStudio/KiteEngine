#ifndef KITE_MATERIAL_HEIGHT_COMMON
#define KITE_MATERIAL_HEIGHT_COMMON

// Linear UNORM8. Codes 0..250 carry height, 251..254 are reserved, 255 is RGB-only.
#define KITE_ORM_ALPHA_HEIGHT_SENTINEL (250.5 / 255.0)

float KiteDecodeORMAlphaHeightOr(float a, float center) {
    return a < KITE_ORM_ALPHA_HEIGHT_SENTINEL ? saturate(a * (255.0 / 250.0)) : center;
}

float KiteDecodeORMAlphaHeight(float a) {
    return KiteDecodeORMAlphaHeightOr(a, 0.5);
}
#endif
