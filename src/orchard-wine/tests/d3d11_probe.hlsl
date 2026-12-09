// Vertex shader: a triangle from the vertex number alone (no buffers). Pixel shader: orange, after
// a loop of arithmetic (the "heavy" one, to tell a real GPU from a processor drawing).
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 p[3] = { float2(-0.8, -0.8), float2(0.0, 0.8), float2(0.8, -0.8) };
    return float4(p[id], 0, 1);
}
float4 vs_full(uint id : SV_VertexID) : SV_Position {
    float2 p[3] = { float2(-1, -1), float2(-1, 3), float2(3, -1) };
    return float4(p[id], 0, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target { return float4(1, 0.5, 0, 1); }
float4 ps_heavy(float4 pos : SV_Position) : SV_Target {
    float v = pos.x * 0.001 + pos.y * 0.002;
    [loop] for (int i = 0; i < 64; ++i) v = sin(v * 1.7 + 0.3) * 0.9 + cos(v) * 0.1;
    return float4(v * 0.5 + 0.5, 0.5, 0, 1);
}
