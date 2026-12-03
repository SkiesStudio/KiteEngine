RWTexture2D<uint> out_ClearCorrHash : register(u0, space2);
cbuffer ClearCorrConstants : register(b0, space0) {
    uint4 u_ClearSize;
};
[numthreads(16, 16, 1)]
void CSClearCorrespondence(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x < u_ClearSize.x && dtid.y < u_ClearSize.y) {
        out_ClearCorrHash[int2(dtid.xy)] = 0u;
    }
}
