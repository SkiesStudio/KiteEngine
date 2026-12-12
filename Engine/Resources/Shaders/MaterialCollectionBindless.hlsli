#ifndef KITE_MPC_BINDLESS_HELPERS_DEFINED
#define KITE_MPC_BINDLESS_HELPERS_DEFINED

// MaterialParameterCollection bindless header at [0..2560) of g_MaterialGraphParamHeap (t1, space9).
// Requires `ByteAddressBuffer g_MaterialGraphParamHeap : register(t1, space9);` declared prior to include.
// Slot stride = 640 B: 32 scalars (128 B) + 32 float4 vectors (512 B).
float KiteLoadMaterialCollectionScalarBindless(uint slotIdx, uint paramIdx) {
    uint s = min(slotIdx, 3u);
    uint p = min(paramIdx, 31u);
    uint byteAddr = s * 640u + p * 4u;
    return asfloat(g_MaterialGraphParamHeap.Load(byteAddr));
}

float4 KiteLoadMaterialCollectionVectorBindless(uint slotIdx, uint paramIdx) {
    uint s = min(slotIdx, 3u);
    uint p = min(paramIdx, 31u);
    uint byteAddr = s * 640u + 128u + p * 16u;
    return asfloat(g_MaterialGraphParamHeap.Load4(byteAddr));
}

#endif
