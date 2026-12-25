/* SPDX-License-Identifier: Apache-2.0 */
#include "emote_motion/core/draw/em_blend_priv.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
/* A padded mask uses the general sampler. Compare it with the linear A8
 * sampler at identical UVs, including subpixel slopes and partial alpha. */
static void compare_mask_strides(void) {
    enum { W = 32, H = 18 };
    em_color_t src[W*H], fast[W*H], reference[W*H];
    uint8_t mask[W*H], padded[(W+1)*H];
    const uint8_t alpha[] = {0,1,2,3, 253,255,253,255, 3,4,128,129,251,252,253,254};
    for (int i = 0; i < W*H; ++i) {
        src[i].full = (uint16_t)(i * 751);
        padded[(i/W)*(W+1) + i%W] = mask[i] = alpha[i%16];
    }
    const em_area_t area = {0,0,W,H}, clip = {1,1,W-1,H-1};
    for (int mode = 0; mode < 4; ++mode) {
        em_sw_blend_img_vertex_t tri[] = {
            {0,0,0,0}, {W*256,0,(mode == 1 ? W/2 : W)*256-4,mode * 64},
            {0,H*256,0,H*256-8}
        };
        if (mode == 3) {
            tri[0].u = (W-1)*256;
            tri[1].u = 0;
        }
        memset(fast, 0x6a, sizeof(fast));
        memcpy(reference, fast, sizeof(fast));
        em_sw_blend_img_triangle_draw(fast,W,&area,&clip,src,W,H,mask,W,255,
                                      tri,tri+1,tri+2,EM_BLEND_TRI_UV_Q8,NULL,0,false);
        em_sw_blend_img_triangle_draw(reference,W,&area,&clip,src,W,H,padded,W+1,255,
                                      tri,tri+1,tri+2,EM_BLEND_TRI_UV_Q8,NULL,0,false);
        assert(memcmp(fast, reference, sizeof(fast)) == 0);
    }
}

/* Compare cross-row and single-row affine spans against the scalar sampler. The mixed masks
 * exercise all 256 A8 values, and odd widths cover vector tails. The reverse
 * mapping and the offset clip also sample the last texture row. */
static void compare_affine_masks(void)
{
    enum { W = 35, H = 15 };
    em_color_t src[W * H], drawn[W * H], reference[W * H];
    uint8_t mask[W * H], padded[(W + 1) * H];
    const em_area_t area = {0, 0, W, H}, clip = {2, 0, W, H};
    for (int i = 0; i < W * H; ++i) {
        src[i].full = (uint16_t)(i * 751 + 17);
    }
    for (int mode = 0; mode < 5; ++mode) {
        for (int alpha = 0; alpha < 256; ++alpha) {
            for (int i = 0; i < W * H; ++i) {
                uint8_t a = mode == 0 ? (uint8_t)alpha : (uint8_t)(alpha + i * 13);
                padded[(i / W) * (W + 1) + i % W] = mask[i] = a;
                drawn[i].full = reference[i].full = (uint16_t)(i * 157 + alpha);
            }
            em_sw_blend_img_vertex_t tri[] = {
                {0, 0, 0, 0}, {W * 256, 0, (W - 1) * 256, 7 * 256},
                {0, H * 256, 0, (H - 1) * 256}
            };
            if (mode >= 3) {
                tri[1].v = 0;
                tri[1].u = (mode == 3 ? W : W / 2) * 256;
            }
            if (mode == 2) {
                for (int i = 0; i < 3; ++i) {
                    tri[i].u = (W - 1) * 256 - tri[i].u;
                    tri[i].v = (H - 1) * 256 - tri[i].v;
                }
            }
            em_sw_blend_img_triangle_draw(drawn, W, &area, &clip, src, W, H, mask, W, 255,
                                          tri, tri + 1, tri + 2, EM_BLEND_TRI_UV_Q8, NULL, 0, false);
            em_sw_blend_img_triangle_draw(reference, W, &area, &clip, src, W, H, padded, W + 1, 255,
                                          tri, tri + 1, tri + 2, EM_BLEND_TRI_UV_Q8, NULL, 0, false);
            assert(memcmp(drawn, reference, sizeof(drawn)) == 0);
        }
    }

    /* An overlapping source observes earlier writes in raster order. */
    const em_sw_blend_img_vertex_t overlap[] = {
        {0, 0, 0, 0}, {W * 256, 0, (W - 2) * 256, 4 * 256},
        {0, H * 256, 0, (H - 4) * 256}
    };
    memset(mask, 255, sizeof(mask));
    memset(padded, 255, sizeof(padded));
    memcpy(drawn, src, sizeof(src));
    memcpy(reference, src, sizeof(src));
    em_sw_blend_img_triangle_draw(drawn, W, &area, &clip, drawn, W, H, mask, W, 255,
                                  overlap, overlap + 1, overlap + 2, EM_BLEND_TRI_UV_Q8, NULL, 0, false);
    em_sw_blend_img_triangle_draw(reference, W, &area, &clip, reference, W, H, padded, W + 1, 255,
                                  overlap, overlap + 1, overlap + 2, EM_BLEND_TRI_UV_Q8, NULL, 0, false);
    assert(memcmp(drawn, reference, sizeof(drawn)) == 0);
}

int main(void) {
  compare_mask_strides();
  compare_affine_masks();
  em_area_t area = {0, 0, 12, 12};
  em_color_t pixels[144], src = {.full = 0xffff};
  uint8_t alpha = 128;
  em_sw_blend_img_vertex_t q[] = {{2 * 256, 2 * 256, 0, 0},
                                   {10 * 256, 2 * 256, 0, 0},
                                   {10 * 256, 10 * 256, 0, 0},
                                   {2 * 256, 10 * 256, 0, 0}};
  for (int winding = 0; winding < 2; winding++) {
    memset(pixels, 0, sizeof(pixels));
    if (!winding) {
      em_sw_blend_img_triangle_draw(
          pixels, 12, &area, &area, &src, 1, 1, &alpha, 1, 255, &q[0], &q[1],
          &q[2], EM_BLEND_TRI_AA_INWARD | 7, NULL, 0, false);
      em_sw_blend_img_triangle_draw(
          pixels, 12, &area, &area, &src, 1, 1, &alpha, 1, 255, &q[0], &q[2],
          &q[3], EM_BLEND_TRI_AA_INWARD | 7, NULL, 0, false);
    } else {
      em_sw_blend_img_triangle_draw(
          pixels, 12, &area, &area, &src, 1, 1, &alpha, 1, 255, &q[2], &q[1],
          &q[0], EM_BLEND_TRI_AA_INWARD | 7, NULL, 0, false);
      em_sw_blend_img_triangle_draw(
          pixels, 12, &area, &area, &src, 1, 1, &alpha, 1, 255, &q[3], &q[2],
          &q[0], EM_BLEND_TRI_AA_INWARD | 7, NULL, 0, false);
    }
    /* Suppress outer-edge AA too, isolating shared-edge ownership from
     * silhouette coverage (which has its own independent oracle). */
    em_color_t black = {0},
                expected = em_blend_color_mix(src, black, 128, false);
    for (int y = 0; y < 12; y++)
      for (int x = 0; x < 12; x++) {
        if (pixels[y * 12 + x].full !=
            (x >= 2 && x < 10 && y >= 2 && y < 10 ? expected.full : 0))
          fprintf(stderr, "winding=%d xy=%d,%d got=%04x expected=%04x\n",
                  winding, x, y, pixels[y * 12 + x].full, expected.full);
        assert(pixels[y * 12 + x].full ==
               (x >= 2 && x < 10 && y >= 2 && y < 10 ? expected.full : 0));
      }
  }
  /* Fractional UV survives setup and is rounded only when sampling. */
  em_color_t tex[] = {{.full = 0xf800}, {.full = 0x001f}};
  for (int i = 0; i < 4; i++)
    q[i].u = 192;
  memset(pixels, 0, sizeof(pixels));
  em_sw_blend_img_triangle_draw(
      pixels, 12, &area, &area, tex, 2, 1, NULL, 0, 255, &q[0], &q[1], &q[2],
      EM_BLEND_TRI_AA_INWARD | EM_BLEND_TRI_UV_Q8, NULL, 0, false);
  assert(pixels[4 * 12 + 7].full == 0x001f);

  /* One subpixel outside the exposed edge still gets AA. Outside the
   * shared diagonal, there is no AA when both exposed edges are inside. */
  const int32_t edge = 2 * 256 + 128 + 1;
  const int32_t end = edge + 6 * 256;
  const em_sw_blend_img_vertex_t fringe[] = {
      {edge, edge, 0, 0}, {end, edge, 0, 0}, {edge, end, 0, 0},
  };
  const em_color_t black = {0};
  const em_color_t fringe_color = em_blend_color_mix(src, black, 127, false);
  memset(pixels, 0, sizeof(pixels));
  em_sw_blend_img_triangle_draw(
      pixels, 12, &area, &area, &src, 1, 1, &alpha, 1, 255,
      &fringe[0], &fringe[1], &fringe[2], 1, NULL, 0, false);
  assert(pixels[4 * 12 + 2].full == fringe_color.full);
  assert(pixels[6 * 12 + 6].full == black.full);

  /* Near-collinear / folded sliver triangle must never trigger signed UV overflow. */
  em_sw_blend_img_vertex_t sliver[3] = {
      {2 * 256, 2 * 256, 0, 0},
      {10 * 256, 10 * 256, 60 * 256, 60 * 256},
      {6 * 256, 6 * 256 + 1, 0, 60 * 256},
  };
  memset(pixels, 0, sizeof(pixels));
  em_sw_blend_img_triangle_draw(
      pixels, 12, &area, &area, tex, 2, 1, NULL, 0, 255,
      &sliver[0], &sliver[1], &sliver[2],
      EM_BLEND_TRI_UV_Q8, NULL, 0, false);
  em_sw_blend_img_triangle_draw(
      pixels, 12, &area, &area, tex, 2, 1, NULL, 0, 255,
      &sliver[0], &sliver[1], &sliver[2],
      EM_BLEND_TRI_AA_INWARD | EM_BLEND_TRI_UV_Q8, NULL, 0, false);

  /* Bilinear fast-span vs padded slow-span parity + premultiplied zero-halo check. */
  {
      enum { BW = 24, BH = 16 };
      em_color_t bsrc[BW * BH], bfast[BW * BH], bref[BW * BH];
      uint8_t bmask[BW * BH], bpadded[(BW + 1) * BH];
      const em_area_t barea = {0, 0, BW, BH}, bclip = {1, 1, BW - 1, BH - 1};
      for (int i = 0; i < BW * BH; ++i) {
          bsrc[i].full = (uint16_t)(i * 1993 + 41);
          bpadded[(i / BW) * (BW + 1) + i % BW] = bmask[i] = (uint8_t)((i * 37) & 0xFF);
          bfast[i].full = bref[i].full = 0x52aa;
      }
      em_sw_blend_img_vertex_t btri[] = {
          {0, 0, 64, 96},
          {BW * 256, 0, (BW - 2) * 256 + 112, 3 * 256 + 48},
          {0, BH * 256, 96, (BH - 2) * 256 + 80},
      };
      em_sw_blend_img_triangle_draw(bfast, BW, &barea, &bclip, bsrc, BW, BH, bmask, BW, 255,
                                    btri, btri + 1, btri + 2,
                                    EM_BLEND_TRI_UV_Q8 | EM_BLEND_TRI_BILINEAR, NULL, 0, false);
      em_sw_blend_img_triangle_draw(bref, BW, &barea, &bclip, bsrc, BW, BH, bpadded, BW + 1, 255,
                                    btri, btri + 1, btri + 2,
                                    EM_BLEND_TRI_UV_Q8 | EM_BLEND_TRI_BILINEAR, NULL, 0, false);
      assert(memcmp(bfast, bref, sizeof(bfast)) == 0);

      /* White opaque texel next to black transparent texel over white dst -> still pure white! */
      em_color_t edge_src[2] = {{.full = 0xffff}, {.full = 0x0000}};
      uint8_t edge_mask[2] = {255, 0};
      for (int i = 0; i < 4; ++i) {
          q[i].u = 128;
          q[i].v = 0;
      }
      for (int i = 0; i < 144; ++i) pixels[i].full = 0xffff;
      em_sw_blend_img_triangle_draw(
          pixels, 12, &area, &area, edge_src, 2, 1, edge_mask, 2, 255, &q[0], &q[1], &q[2],
          EM_BLEND_TRI_AA_INWARD | EM_BLEND_TRI_UV_Q8 | EM_BLEND_TRI_BILINEAR | 7, NULL, 0, false);
      assert(pixels[4 * 12 + 7].full == 0xffff);
  }

  puts("triangles: shared diagonal alpha has one owner in both windings; "
       "fractional UV; bilinear premul zero-halo; degenerate sliver safety: PASS");
  return 0;
}
