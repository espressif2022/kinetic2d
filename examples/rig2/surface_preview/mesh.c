/* Host prototype. Vertex correspondence is authored once per surface. Each
 * triangle projects both UV charts and a local visibility weight into the
 * player's depth buffer. Textures are premultiplied BGRA. */
#include <math.h>
#include <stdint.h>

typedef struct { float x, y, z, u, v, s, t, mix; } Vertex;
typedef struct { int w, h; const uint8_t *p; const float *distance; } Map;

static inline void sample(Map src, float u, float v, float *c) {
    u = fmaxf(0, fminf(src.w-1.001f, u));
    v = fmaxf(0, fminf(src.h-1.001f, v));
    int x = (int)u, y = (int)v, stride = src.w*4;
    float dx = u-x, dy = v-y;
    const uint8_t *p = src.p + y*stride + 4*x;
    for (int k=0; k<4; ++k, ++p)
        c[k] = ((1-dx)*p[0]+dx*p[4])*(1-dy) + ((1-dx)*p[stride]+dx*p[stride+4])*dy;
}

static inline float edge(Map m, float u, float v) {
    u = fmaxf(0, fminf(m.w-1.001f, u));
    v = fmaxf(0, fminf(m.h-1.001f, v));
    int x = (int)u, y = (int)v;
    float dx = u-x, dy = v-y;
    const float *p = m.distance + y*m.w + x;
    return ((1-dx)*p[0]+dx*p[1])*(1-dy) + ((1-dx)*p[m.w]+dx*p[m.w+1])*dy;
}

static void triangle(int w, int h, uint8_t *rgb, float *depth, Map m, Map n,
                     Vertex a, Vertex b, Vertex c, float opacity) {
    float bx = b.x-a.x, by = b.y-a.y, cx = c.x-a.x, cy = c.y-a.y;
    float det = bx*cy - by*cx;
    if (fabsf(det) < 1e-6f) return;
    int x0 = fmaxf(0, floorf(fminf(a.x, fminf(b.x,c.x))));
    int x1 = fminf(w, ceilf(fmaxf(a.x, fmaxf(b.x,c.x))));
    int y0 = fmaxf(0, floorf(fminf(a.y, fminf(b.y,c.y))));
    int y1 = fminf(h, ceilf(fmaxf(a.y, fmaxf(b.y,c.y))));
    bx /= det; by /= det; cx /= det; cy /= det;
    for (int y=y0; y<y1; y++) for (int x=x0; x<x1; x++) {
        float dx = x+.5f-a.x, dy = y+.5f-a.y;
        float j = dx*cy - dy*cx, k = dy*bx - dx*by, i = 1-j-k;
        if (i < -1e-5f || j < -1e-5f || k < -1e-5f) continue;
#define VALUE(v) (a.v*i + b.v*j + c.v*k)
        float z = VALUE(z);
        int index = y*w+x;
        if (z >= depth[index]) continue;
        float p[4], q[4], t = fminf(1, fmaxf(0, VALUE(mix)));
        sample(m, VALUE(u), VALUE(v), p);
        if (t > 1.e-5f && m.distance && n.distance) {
            sample(n, VALUE(s), VALUE(t), q);
            // Interpolate contour distance to preserve one outline.
            float da = edge(m, VALUE(u), VALUE(v)), db = edge(n, VALUE(s), VALUE(t));
            float coverage = fminf(1, fmaxf(0, .5f+.5f*(da+t*(db-da))));
            if (coverage <= 0) continue;
            for (int ch=0; ch<4; ch++) p[ch] += t*(q[ch]-p[ch]);
            if (p[3] <= 0) continue;
            float gain = coverage * 255 / p[3];
            for (int ch=0; ch<4; ch++) p[ch] *= gain;
        }
#undef VALUE
        float alpha = opacity*p[3]/255.f;
        if (alpha < .001f) continue;
        uint8_t *dst = rgb + index*3;
        for (int ch=0; ch<3; ch++)
            dst[ch] = (uint8_t)fminf(255.f, dst[ch]*(1-alpha) + opacity*p[ch]+.5f);
        if (alpha > .60f) depth[index] = z;
    }
}

void draw(int w, int h, uint8_t *rgb, float *depth, Map m, Map n,
          const Vertex *v, int rows, int cols, float opacity) {
    for (int y=0; y<rows-1; ++y) for (int x=0; x<cols-1; ++x) {
        const Vertex *a = v+y*cols+x, *b = a+cols;
        triangle(w,h,rgb,depth,m,n,a[0],a[1],b[1],opacity);
        triangle(w,h,rgb,depth,m,n,a[0],b[1],b[0],opacity);
    }
}
