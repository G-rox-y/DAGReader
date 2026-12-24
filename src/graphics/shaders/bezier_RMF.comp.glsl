#version 450 core

layout(local_size_x = 64) in;

// input buffers
struct ControlPoints { vec4 P[4]; };
struct Appearance { uint color; uint flags; vec2 halfExt; };

layout(std430, binding = 0) readonly buffer Points { ControlPoints pts[]; };
layout(std430, binding = 1) readonly buffer Appearances { Appearance aps[]; };

// selection output (same as before)
layout(std430, binding = 2) buffer OutputBuffer {
    int IDs[1024];
    float Dists[1024];
};

// generated mesh output
struct VertexOut { vec4 pos; vec4 color; };
layout(std430, binding = 3) buffer MeshOutput { VertexOut meshVerts[]; };
layout(std430, binding = 4) buffer MeshIndices { uint meshIndices[]; };
layout(std430, binding = 5) buffer LineOutput { VertexOut lineVerts[]; };
layout(std430, binding = 6) buffer LineIndices { uint lineIndices[]; };
layout(std430, binding = 7) buffer DrawCounts { uint meshVertCount; uint meshIdxCount; uint lineVertCount; uint lineIdxCount; uint selCount; };

// per-frame uniforms (std140, matches FrameUBO on the C++ side)
layout(std140, binding = 8) uniform FrameUBO {
    mat4  MVP;
    vec4  CamPos;
    vec4  MouseNear;
    vec4  MouseFar;
    float PxPerRad;
    uint meshVertCapacity;
    uint meshIdxCapacity;
    uint lineVertCapacity;
    uint lineIdxCapacity;
};

// constants
const ivec2 corners[4] = ivec2[](ivec2(-1,-1), ivec2(-1,+1), ivec2(+1,+1), ivec2(+1,-1));
const float PI = 3.14159265;

// bezier helpers
vec3 bezier(vec4 P[4], float u) {
    float o = 1.0 - u;
    return P[0].xyz * (o*o*o) + P[1].xyz * (3.0*u*o*o) + P[2].xyz * (3.0*u*u*o) + P[3].xyz * (u*u*u);
}
vec3 bezierDeriv(vec4 P[4], float u) {
    vec3 a = 3.0 * (P[1].xyz - P[0].xyz);
    vec3 b = 6.0 * (P[2].xyz - P[1].xyz);
    vec3 c = 3.0 * (P[3].xyz - P[2].xyz);
    return a*(1.0-u)*(1.0-u) + b*(1.0-u)*u + c*u*u;
}

float point2Mouse(vec3 pt) {
    vec3 dir = normalize(MouseFar.xyz - MouseNear.xyz);
    vec3 toN = pt - MouseNear.xyz;
    vec3 closest = MouseNear.xyz + dir * dot(toN, dir);
    return length(pt - closest);
}

// tess level logic
float computeTess(ControlPoints b, float halfExt) {
    vec3 c[4], d[4];
    for (int i = 0; i < 4; i++) c[i] = b.P[i].xyz - CamPos.xyz;

    bool veryClose = false;
    for (int i = 0; i < 4; i++) if (length(c[i]) < 1e-4) veryClose = true;

    float angularDiam;
    if (veryClose) {
        angularDiam = PI;
    } else {
        for (int i = 0; i < 4; i++) d[i] = normalize(c[i]);
        float chord = asin(clamp(length(cross(d[0], d[3])), 0.0, 1.0));
        vec3 sumDir = d[0] + d[1] + d[2] + d[3];
        vec3 avg = normalize(sumDir);
        if (length(sumDir) < 0.5) { // this means that the curve most likely wraps around the camera
            angularDiam = PI;
        } else {
            float ms = 0.0;
            for (int i = 0; i < 4; i++) ms = max(ms, length(cross(avg, d[i])));
            angularDiam = max(chord, 2.0 * asin(clamp(ms, 0.0, 1.0)));
        }
    }
    float pxSpan = angularDiam * PxPerRad;

    float maxAllowedTess = 8;
    float farthest = 0.0;
    for(int i = 0; i < 4; i++) farthest = max(farthest, length(c[i]));
    if (farthest > 1e-4){
        float widthAngularDiam = halfExt / (farthest * PI);
        maxAllowedTess = angularDiam / (widthAngularDiam * 20.0);
    }

    // calculate how curved is the curve
    vec3 chordVec = b.P[3].xyz - b.P[0].xyz;
    float chordLen = length(chordVec);
    float normDev = 0.0;
    if (chordLen > 1e-6) {
        float pd = max(length(cross(b.P[1].xyz - b.P[0].xyz, chordVec)),
            length(cross(b.P[2].xyz - b.P[0].xyz, chordVec))) / chordLen;
        normDev = clamp(pd / chordLen, 0.0, 1.0);
    }
    float tess = (pxSpan * (1.0 + 3.0 * normDev)) / 3.0;
    return clamp(tess, 2.0, maxAllowedTess);
}

// Curve frame helpers
struct Frame { vec3 T; vec3 N; vec3 B; };

// this function expects F.T to be set
void calcRMF(inout Frame F, in Frame Fprev, vec3 v1) {
    float c1 = 2/dot(v1, v1);
    vec3 NprevL = Fprev.N - c1 * dot(v1, Fprev.N) * v1;
    vec3 TprevL = Fprev.T - c1 * dot(v1, Fprev.T) * v1;
    vec3 v2 = F.T - TprevL;
    float c2 = 2/dot(v2, v2);
    F.N = NprevL - c2 * dot(v2, NprevL) * v2;
    F.B = cross(F.T, F.N);
}

// i = corner index, used only for body shading (i%2==0 -> darken)
VertexOut makePoint(vec3 p, Frame F, vec2 h, ivec2 cor, vec4 col, bool end, int i) {
    vec3 world = p + h.x * cor.x * F.N + h.y * cor.y * F.B;
    vec4 c = col;
    if (i%2==0) c.rgb *= 0.9;
    return VertexOut(MVP * vec4(world, 1.0), c);
}

void emitMeshVert(inout uint vOff, inout uint lv, VertexOut v) { meshVerts[vOff + lv++] = v; }
void emitMeshIdx(inout uint iOff, inout uint li, uint a, uint b, uint c) {
    meshIndices[iOff + li++] = a;
    meshIndices[iOff + li++] = b;
    meshIndices[iOff + li++] = c;
}
void emitLineVert(inout uint vOff, inout uint lv, VertexOut v) { lineVerts[vOff + lv++] = v; }
void emitLineIdx(inout uint iOff, inout uint li, uint a, uint b) {
    lineIndices[iOff + li++] = a;
    lineIndices[iOff + li++] = b;
}

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= pts.length()) return;

    ControlPoints b = pts[idx];
    Appearance a = aps[idx];
    vec4 baseColor = unpackUnorm4x8(a.color);

    // Early frustum cull — all 4 control points outside any one clip plane?
    {
        bool outL = true, outR = true, outB = true, outT = true, outN = true, outF = true;
        for (int i = 0; i < 4; i++) {
            vec4 c = MVP * b.P[i];
            outL = outL && (c.x < -c.w);
            outR = outR && (c.x >  c.w);
            outB = outB && (c.y < -c.w);
            outT = outT && (c.y >  c.w);
            outN = outN && (c.z <  0.0);   // Vulkan near plane
            outF = outF && (c.z >  c.w);
        }
        if (outL || outR || outB || outT || outN || outF)
            return;
    }

    // tesselation data
    float tess = computeTess(b, a.halfExt.x);
    int numSegs = max(2, int(floor(tess * 0.5 + 0.5)) * 2); // nearest even, same as hw

    vec3 Pos0 = bezier(b.P, 0.0);

    // selection logic
    float D0 = point2Mouse(Pos0);
    if (D0 < a.halfExt.x * 9.0) {
        uint ac = atomicAdd(selCount, 1);
        if (ac < 1024) {
            IDs[ac] = int(idx);
            Dists[ac] = D0;
        }
    }

    // calc the angular segment width in pixels
    float closest = 1e10;
    for(int i = 0; i < 4; i++) closest = min(closest, length(b.P[i].xyz - CamPos.xyz));
    float asw = atan(max(a.halfExt.x, a.halfExt.y), closest) * PxPerRad * 2;

    // if the segment is too far away, just draw it as a line
    if (asw < 0.5) {
        uint vOff = atomicAdd(lineVertCount, numSegs+1);
        uint iOff = atomicAdd(lineIdxCount, numSegs*2);
        if (vOff+numSegs+1 > lineVertCapacity || iOff+numSegs*2 > lineIdxCapacity)
            return;
        uint lv = 0; // local vertex offset inside this curve
        uint li = 0; // local index offset inside this curve
        emitLineVert(vOff, lv, VertexOut(MVP * vec4(bezier(b.P, 0.0), 1.0), baseColor));
        for (int seg = 0; seg < numSegs; seg++) {
            float u = float(seg + 1) / float(numSegs);
            vec3 pos = bezier(b.P, u);

            float idist = point2Mouse(pos);
            if (idist < a.halfExt.x * 9.0) {
                uint ac = atomicAdd(selCount, 1);
                if (ac < 1024) {
                    IDs[ac] = int(idx);
                    Dists[ac] = idist;
                }
            }

            emitLineVert(vOff, lv, VertexOut(MVP * vec4(pos, 1.0), baseColor));
            emitLineIdx(iOff, li, vOff+seg, vOff+seg+1);
        }
        return;
    }

    // init frame data
    Frame F0;
    F0.T = normalize(bezierDeriv(b.P, 0.0));
    F0.N = normalize(cross(((abs(F0.T.y) > 0.9) ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0)), F0.T));
    F0.B = cross(F0.T, F0.N);

    // data for index buffer
    uint nRings = uint(numSegs) + 1; //shared seams
    uint myVerts = 4*nRings; // start cap + body + end cap
    uint myIdx = 6 + 24*uint(numSegs) + 6; // caps + body tris + caps

    uint vOff = atomicAdd(meshVertCount, myVerts);
    uint iOff = atomicAdd(meshIdxCount, myIdx);

    if (vOff+myVerts > meshVertCapacity || iOff+myIdx > meshIdxCapacity)
        return;

    uint lv = 0; // local vertex offset inside this curve
    uint li = 0; // local index offset inside this curve

    // first ring
    for (int c = 0; c < 4; c++)
        emitMeshVert(vOff, lv, makePoint(Pos0, F0, a.halfExt, corners[c], baseColor, false, c));

    emitMeshIdx(iOff, li, vOff+2, vOff+1, vOff+0);
    emitMeshIdx(iOff, li, vOff+3, vOff+2, vOff+0);

    uint prevRing = 0; // local vertex index where the previous ring starts
    Frame prevFrame = F0;
    vec3 prevPos = Pos0;
    // body segments + end cap
    for (int seg = 1; seg <= int(numSegs); seg++) {
        float u = float(seg) / float(numSegs);
        vec3 pos = bezier(b.P, u);
        Frame F;
        F.T = normalize(bezierDeriv(b.P, u));
        calcRMF(F, prevFrame, pos-prevPos);

        float idist = point2Mouse(pos);
        if (idist < a.halfExt.x * 9.0) {
            uint ac = atomicAdd(selCount, 1);
            if (ac < 1024) {
                IDs[ac] = int(idx);
                Dists[ac] = idist;
            }
        }

        uint nextRing = lv;
        for (int c = 0; c < 4; c++)
            emitMeshVert(vOff, lv, makePoint(pos, F, a.halfExt, corners[c], baseColor, false, c));

        // 4 faces, each 2 triangles = 8 triangles per segment
        for (int side = 0; side < 4; side++) {
            int c0 = side;
            int c1 = (side + 1) % 4;

            uint p0 = vOff + prevRing + c0;
            uint p1 = vOff + prevRing + c1;
            uint n0 = vOff + nextRing + c0;
            uint n1 = vOff + nextRing + c1;

            emitMeshIdx(iOff, li, n0, p0, p1);
            emitMeshIdx(iOff, li, n0, p1, n1);
        }

        prevRing = nextRing;
        prevFrame = F;
        prevPos = pos;
    }

    emitMeshIdx(iOff, li, vOff+prevRing+0, vOff+prevRing+1, vOff+prevRing+2);
    emitMeshIdx(iOff, li, vOff+prevRing+2, vOff+prevRing+3, vOff+prevRing+0);
}
