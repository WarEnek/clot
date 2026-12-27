// Direct3D 11 port of src/composite.metal. Coordinates start at the top left.
Texture2D<float4> src : register(t0);
Texture2D<float4> soft : register(t1);
SamplerState linearSampler : register(s0);
RWTexture2D<unorm float4> dst : register(u0);
RWByteAddressBuffer planes : register(u1);
cbuffer Scene : register(b0) {
    float4 box, camera, pointer, click;
    float4 rects[8];
    float2 size, delta;
};

float roundedBox(float2 p, float2 halfExtent, float radius) {
    float2 d=abs(p)-halfExtent+radius;
    return length(max(d,0.0f))+min(max(d.x,d.y),0.0f)-radius;
}

float arrow(float2 p) {
    static const float2 pts[]={{0,0},{1,31},{9,23},{16,37},{22,34},{15,21},{27,20}};
    float d=1e6f;
    bool inside=false;
    [unroll] for (int i=0;i<7;i++) {
        int j=(i+6)%7;
        float2 a=pts[j], b=pts[i], e=b-a, w=p-a;
        float2 v=w-e*saturate(dot(w,e)/dot(e,e));
        d=min(d,dot(v,v));
        if ((a.y>p.y)!=(b.y>p.y) && p.x<(b.x-a.x)*(p.y-a.y)/(b.y==a.y ? 1 : b.y-a.y)+a.x)
            inside=!inside;
    }
    return sqrt(d)*(inside?-1.0f:1.0f);
}

float3 backdrop(float2 uv, int theme) {
    if (theme==1) return float3(0.879,0.883,0.89);
    float t=saturate(dot(uv,float2(.67,-.51))+.39);
    if (theme==2) {
        float3 color=lerp(float3(.17,.18,.47),float3(.61,.50,.92),smoothstep(.0,.73,t));
        return lerp(color,float3(1,.70,.53),smoothstep(.47,1.14,t+uv.y*.19));
    }
    float u=length((uv-float2(.74,-.32))*float2(1.05,.82));
    float3 c=lerp(float3(.079,.009,.033),float3(.94,.077,.153),1-smoothstep(.15,1.19,u));
    return c+float3(.45,.021,.065)*(1-smoothstep(0.0,.76,length(uv-float2(.08,1.14))));
}


// Average a 4x4 source footprint with four bilinear reads before decimation.
// Both blur passes operate on the whole window, independent of the camera.
[numthreads(8,8,1)]
void reduce4(uint2 gid : SV_DispatchThreadID) {
    if (any(gid >= uint2(size))) return;
    float2 uv=(float2(gid)+.5)/size, d=.25/size;
    float2 e=float2(d.x,-d.y);
    dst[gid]=.25*(src.SampleLevel(linearSampler,uv-d,0)+src.SampleLevel(linearSampler,uv+d,0)
                  +src.SampleLevel(linearSampler,uv-e,0)+src.SampleLevel(linearSampler,uv+e,0));
}

// Separable 25-tap Gaussian (sigma 4). Pair adjacent taps in the sampler.
[numthreads(8,8,1)]
void gaussian(uint2 gid : SV_DispatchThreadID) {
    if (any(gid >= uint2(size))) return;
    static const float2 taps[]={{1.476580,.18500332},{3.445530,.13601227},{5.414899,.07817687},
                             {7.384912,.03512782},{9.355775,.01233833},{11.327668,.00338721}};
    float2 uv=(float2(gid)+.5)/size;
    float4 color=.09990836*src.SampleLevel(linearSampler,uv,0);
    for (int i=0;i<6;i++) {
        float2 d=delta*taps[i].x;
        color+=taps[i].y*(src.SampleLevel(linearSampler,uv-d,0)+src.SampleLevel(linearSampler,uv+d,0));
    }
    dst[gid]=color;
}

[numthreads(8,8,1)]
void composite(uint2 gid : SV_DispatchThreadID) {
    if (any(gid >= uint2(size))) return;
    float2 p=float2(gid)+.5;
    float2 b=box.zw, q=p-box.xy;
    float s=pointer.w;
    float radius=min(25*s,min(b.x,b.y)*.095);
    float d=roundedBox(q-b*.5,b*.5,radius);
    float3 col=backdrop(p/size,int(camera.w));
    float shadow=max(0.0f,roundedBox(q-b*.5-float2(0,20*s),b*.5,radius));
    col*=1-.54*exp(-shadow*shadow/(2*32*32*s*s));
    if (d<1) {
        float zoom=camera.x;
        float2 pan=camera.yz;
        float2 uv=(q/b+pan)/zoom;
        // Inverse framing maps this fragment back to the original window.
        // Select the source there, before adding the pointer or click effects.
        bool blur=false;
        for (int i=0;i<int(click.z);i++) {
            float4 r=rects[i];
            blur=blur || (all(uv>=r.xy) && all(uv<r.zw));
        }
        float4 v=blur ? soft.SampleLevel(linearSampler,uv,0) : src.SampleLevel(linearSampler,uv,0);
        float3 color=v.rgb+(1-v.a)*col;
        float age=pointer.z;
        if (age>=0 && age<.53) {
            float t=age/.53;
            float2 o=(click.xy*zoom-pan)*b;
            float r=length(q-o)/s;
            float ring=14+46*(1-(1-t)*(1-t)*(1-t));
            float3 accent=camera.w==0?float3(.898,.102,.192):float3(.29,.48,1);
            color=lerp(color,accent,(1-smoothstep(ring-3,ring+2,r))*.23*(1-t));
            color=lerp(color,1.0.xxx, (1-smoothstep(1.0,2.1,abs(r-ring+1.6)))*(1-t)*.9);
            color=lerp(color,accent,(1-smoothstep(1.4,2.5,abs(r-ring)))*(1-t));
        }
        float2 m=(q-(pointer.xy*zoom-pan)*b)/s;
        if (pointer.x>=0 && all(m>float2(-16,-16)) && all(m<float2(51,60))) {
            float2 pt=m/(1-.15*exp(-max(0.0f,age)*14));
            float edge=arrow(pt);
            color*=1-.37*(1-smoothstep(-1.0,8.0,arrow(pt-float2(1.4,3.4))));
            color=lerp(color,1.0.xxx,1-smoothstep(1.6,2.9,edge));
            color=lerp(color,float3(.035,.035,.045),1-smoothstep(-.8,.4,edge));
        }
        color=lerp(color,1.0.xxx,.29*smoothstep(-2*s,-.6*s,d));
        col=lerp(col,color,1-smoothstep(-.65,.65,d));
    }
    dst[gid]=float4(col,1);
}


// Four pixels by two rows yield two packed Y words and one interleaved
// chroma word. The encoder expects limited-range, 4:2:0 BT.709 NV12.
uint pack4(float4 v) {
    uint4 b = uint4(round(v));
    return b.x | (b.y<<8) | (b.z<<16) | (b.w<<24);
}
float y709(float3 rgb) { return dot(rgb, float3(.2126, .7152, .0722)); }
float2 chroma(float3 rgb) {
    return 128 + (rgb.br - y709(rgb)) * float2(112/.9278, 112/.7874);
}
[numthreads(8,8,1)]
void nv12(uint2 gid : SV_DispatchThreadID) {
    uint2 p = gid * uint2(4,2);
    if (any(p >= uint2(size))) return;
    uint w = uint(size.x);
    float3 pair[2] = { float3(0,0,0), float3(0,0,0) };
    [unroll] for (uint row=0;row<2;row++) {
        float4 y;
        [unroll] for (uint col=0;col<4;col++) {
            float3 rgb = src.Load(int3(p+uint2(col,row),0)).rgb;
            y[col] = 16 + 219*y709(rgb);
            pair[col/2] += rgb*.25;
        }
        planes.Store((p.y+row)*w+p.x, pack4(y));
    }
    planes.Store((uint(size.y)+gid.y)*w+p.x, pack4(float4(chroma(pair[0]),chroma(pair[1]))));
}
