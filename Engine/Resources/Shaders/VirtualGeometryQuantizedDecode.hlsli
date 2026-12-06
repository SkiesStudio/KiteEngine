#ifndef KITE_VIRTUAL_GEOMETRY_QUANTIZED_DECODE_HLSLI
#define KITE_VIRTUAL_GEOMETRY_QUANTIZED_DECODE_HLSLI

// Shared quantized cluster & VPAG page decode helpers for GPU shaders (DXIL + SPIR-V).

#ifndef KITE_CDGQ_MAGIC
#define KITE_CDGQ_MAGIC                    0x51474443u
#endif
#ifndef KITE_CDGQ_VERSION
#define KITE_CDGQ_VERSION                  2u
#endif
#ifndef KITE_CDGQ_DELTA_BIAS
#define KITE_CDGQ_DELTA_BIAS               8192
#endif
#ifndef KITE_CDGQ_QVERT_STRIDE
#define KITE_CDGQ_QVERT_STRIDE             12u
#endif
#ifndef KITE_CDGQ_QHEADER_STRIDE
#define KITE_CDGQ_QHEADER_STRIDE           48u
#endif
#ifndef KITE_CDGQ_FLAG_EXTERIOR_BOUNDARY
#define KITE_CDGQ_FLAG_EXTERIOR_BOUNDARY   1u
#endif
#ifndef KITE_CDGQ_FLAG_HAS_TANGENT
#define KITE_CDGQ_FLAG_HAS_TANGENT         2u
#endif
#ifndef KITE_VPAG_MAGIC
#define KITE_VPAG_MAGIC                    0x47415056u
#endif

struct KiteQuantizedClusterPayloadHeader {
    uint Magic;
    uint Version;
    uint NodeCount;
    int  QuantizeStepShift;
    uint HeadersByteOffset;
    uint VerticesByteOffset;
    uint TrianglesByteOffset;
    uint TotalPayloadBytes;
};

struct KiteVirtualGeometryPageHeader {
    uint Magic;
    uint PageIndex;
    uint ClusterCount;
    uint GroupCount;
    uint QuantizedHeadersByteOffset;
    uint VerticesByteOffset;
    uint TrianglesByteOffset;
    uint DAGNodeIndicesByteOffset;
    uint TotalUncompressedBytes;
    int  QuantizeStepShift;
    uint PayloadCRC32;
    uint Flags;
};

struct KiteQuantizedClusterHeader {
    int3   Origin;
    int    QuantizeStepShift;
    float2 UVMin;
    float2 UVRange;
    uint   VertexByteOffset;
    uint   TriangleByteOffset;
    uint   VertexCount;
    uint   TriangleCount;
};

struct KiteDecodedClusterVertex {
    float3 Position;
    float3 Normal;
    float4 Tangent;
    float2 UV0;
    uint   Flags;
};

inline KiteQuantizedClusterPayloadHeader KiteLoadQuantizedClusterPayloadHeader(ByteAddressBuffer payload, uint baseOffset) {
    KiteQuantizedClusterPayloadHeader h;
    uint4 w0 = payload.Load4(baseOffset + 0u);
    uint4 w1 = payload.Load4(baseOffset + 16u);
    h.Magic               = w0.x;
    h.Version             = w0.y;
    h.NodeCount           = w0.z;
    h.QuantizeStepShift   = asint(w0.w);
    h.HeadersByteOffset   = w1.x;
    h.VerticesByteOffset  = w1.y;
    h.TrianglesByteOffset = w1.z;
    h.TotalPayloadBytes   = w1.w;
    return h;
}

inline KiteVirtualGeometryPageHeader KiteLoadVirtualGeometryPageHeader(ByteAddressBuffer pagePool, uint pageByteOffset) {
    KiteVirtualGeometryPageHeader h;
    uint4 w0 = pagePool.Load4(pageByteOffset + 0u);
    uint4 w1 = pagePool.Load4(pageByteOffset + 16u);
    uint4 w2 = pagePool.Load4(pageByteOffset + 32u);
    h.Magic                      = w0.x;
    h.PageIndex                  = w0.y;
    h.ClusterCount               = w0.z;
    h.GroupCount                 = w0.w;
    h.QuantizedHeadersByteOffset = w1.x;
    h.VerticesByteOffset         = w1.y;
    h.TrianglesByteOffset        = w1.z;
    h.DAGNodeIndicesByteOffset   = w1.w;
    h.TotalUncompressedBytes     = w2.x;
    h.QuantizeStepShift          = asint(w2.y);
    h.PayloadCRC32               = w2.z;
    h.Flags                      = w2.w;
    return h;
}

inline KiteQuantizedClusterHeader KiteLoadQuantizedClusterHeader(ByteAddressBuffer payload, uint baseOffset, uint headersByteOffset, uint nodeIndex) {
    KiteQuantizedClusterHeader h;
    uint addr = baseOffset + headersByteOffset + nodeIndex * KITE_CDGQ_QHEADER_STRIDE;
    uint4 w0 = payload.Load4(addr + 0u);
    uint4 w1 = payload.Load4(addr + 16u);
    uint4 w2 = payload.Load4(addr + 32u);
    h.Origin             = int3(asint(w0.x), asint(w0.y), asint(w0.z));
    h.QuantizeStepShift  = asint(w0.w);
    h.UVMin              = float2(asfloat(w1.x), asfloat(w1.y));
    h.UVRange            = float2(asfloat(w1.z), asfloat(w1.w));
    h.VertexByteOffset   = w2.x;
    h.TriangleByteOffset = w2.y;
    h.VertexCount        = w2.z;
    h.TriangleCount      = w2.w;
    return h;
}

inline float3 KiteDecodeOctNormal16(uint octX8, uint octY8) {
    float2 f = float2(float(octX8), float(octY8)) * (2.0 / 255.0) - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    float len2 = dot(n, n);
    return (len2 > 1e-12) ? (n * rsqrt(len2)) : float3(0.0, 0.0, 1.0);
}

inline void KiteBuildOrthonormalBasis(float3 n, out float3 b0, out float3 b1) {
    float s = (n.z >= 0.0) ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float b = n.x * n.y * a;
    b0 = float3(1.0 + s * n.x * n.x * a, s * b, -s * n.x);
    b1 = float3(b, s + n.y * n.y * a, -n.y);
}

inline KiteDecodedClusterVertex KiteDecodeQuantizedClusterVertex(
    ByteAddressBuffer payload,
    uint baseOffset,
    KiteQuantizedClusterHeader ch,
    uint localVertexIndex)
{
    uint addr = baseOffset + ch.VertexByteOffset + localVertexIndex * KITE_CDGQ_QVERT_STRIDE;
    uint3 w = payload.Load3(addr);

    int3 delta = int3(
        int(w.x & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int((w.x >> 14u) & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int(w.y & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS);

    float step = exp2(float(ch.QuantizeStepShift));
    KiteDecodedClusterVertex outV;
    outV.Position = float3(ch.Origin + delta) * step;

    uint octX = (w.y >> 14u) & 0xFFu;
    uint octY = (w.y >> 22u) & 0xFFu;
    outV.Normal = KiteDecodeOctNormal16(octX, octY);

    float3 b0, b1;
    KiteBuildOrthonormalBasis(outV.Normal, b0, b1);
    float angle = float(w.z & 0x3FFu) * (6.28318530717958647692 / 1024.0);
    float tanSign = ((w.y >> 30u) & 1u) != 0u ? -1.0 : 1.0;
    float3 tangentDir = cos(angle) * b0 + sin(angle) * b1;
    outV.Tangent = float4(tangentDir, tanSign);

    uint uQ = (w.z >> 10u) & 0x7FFu;
    uint vQ = (w.z >> 21u) & 0x7FFu;
    outV.UV0 = ch.UVMin + float2(float(uQ), float(vQ)) * (ch.UVRange / 2047.0);
    outV.Flags = (w.x >> 28u) & 0xFu;
    return outV;
}

inline float3 KiteDecodeQuantizedClusterPosition(
    ByteAddressBuffer payload,
    uint baseOffset,
    KiteQuantizedClusterHeader ch,
    uint localVertexIndex)
{
    uint addr = baseOffset + ch.VertexByteOffset + localVertexIndex * KITE_CDGQ_QVERT_STRIDE;
    uint2 w = payload.Load2(addr);

    int3 delta = int3(
        int(w.x & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int((w.x >> 14u) & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS,
        int(w.y & 0x3FFFu) - KITE_CDGQ_DELTA_BIAS);

    float step = exp2(float(ch.QuantizeStepShift));
    return float3(ch.Origin + delta) * step;
}

inline uint3 KiteLoadClusterLocalTriangleIndices(
    ByteAddressBuffer payload,
    uint baseOffset,
    KiteQuantizedClusterHeader ch,
    uint localTriIndex)
{
    uint byteIdx = ch.TriangleByteOffset + localTriIndex * 3u;
    uint aligned = byteIdx & ~3u;
    uint shift = byteIdx - aligned;
    uint w0 = payload.Load(baseOffset + aligned);
    uint w1 = (shift > 1u) ? payload.Load(baseOffset + aligned + 4u) : 0u;
    uint i0 = (w0 >> (shift * 8u)) & 0xFFu;
    uint byte1 = shift + 1u;
    uint i1 = (byte1 < 4u) ? ((w0 >> (byte1 * 8u)) & 0xFFu) : ((w1 >> ((byte1 - 4u) * 8u)) & 0xFFu);
    uint byte2 = shift + 2u;
    uint i2 = (byte2 < 4u) ? ((w0 >> (byte2 * 8u)) & 0xFFu) : ((w1 >> ((byte2 - 4u) * 8u)) & 0xFFu);
    return uint3(i0, i1, i2);
}

#endif // KITE_VIRTUAL_GEOMETRY_QUANTIZED_DECODE_HLSLI
