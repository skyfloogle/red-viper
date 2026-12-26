#include <stdlib.h>
#include <string.h>

#include "vb_dsp.h"
#include "v810_cpu.h"
#include "v810_mem.h"
#include "vb_set.h"
#include "video_hard_internal.h"

AffineCacheEntry tileMapCache[AFFINE_CACHE_SIZE];

vertex *vbuf, *vcur;
avertex *avbuf, *avcur;

uint16_t *rgba4_framebuffers;


void video_hard_init(void) {
    tVBOpt.GPU_AVAILABLE = true;
	gpu_init();
	gpu_blend_default();

	vbuf = linearAlloc(sizeof(vertex) * VBUF_SIZE);
	avbuf = linearAlloc(sizeof(avertex) * AVBUF_SIZE);

	rgba4_framebuffers = linearAlloc(384 * DOWNLOADED_FRAMEBUFFER_WIDTH * 2 * 2);

	gpu_set_opaque(false);
}

void video_hard_quit() {
    if (tVBOpt.GPU_AVAILABLE) {
        tVBOpt.GPU_AVAILABLE = false;
        gpu_quit();
        linearFree(vbuf);
        linearFree(avbuf);
        linearFree(rgba4_framebuffers);
    }
}

// returns vertex count
int render_affine_cache(int mapid, vertex *vbuf, vertex *vcur, int umin, int umax, int vmin, int vmax) {
	int vcount = 0;

	int cache_id = mapid % AFFINE_CACHE_SIZE;
	AffineCacheEntry *cache = &tileMapCache[cache_id];
	bool force_redraw = cache->bg == -1
	    || (cache->GPLT_all & cache->GPLT_mask) != (vb_state->tVIPREG.GPLT_all & cache->GPLT_mask);
	int old_umin = cache->lumin;
	int old_umax = cache->lumax;
	int old_vmin = cache->lvmin;
	int old_vmax = cache->lvmax;
	// move the bounds only if newly used this frame or if bigger
	if (cache->umin > umin || !cache->used)
		cache->umin = umin;
	if (cache->umax < umax || !cache->used)
		cache->umax = umax;
	if (cache->vmin > vmin || !cache->used)
		cache->vmin = vmin;
	if (cache->vmax < vmax || !cache->used)
		cache->vmax = vmax;

	// increase old bounds if current bounds are bigger or if cache was forcefully invalidated
	if (cache->lumin > umin || force_redraw)
		cache->lumin = umin;
	if (cache->lumax < umax || force_redraw)
		cache->lumax = umax;
	if (cache->lvmin > vmin || force_redraw)
		cache->lvmin = vmin;
	if (cache->lvmax < vmax || force_redraw)
		cache->lvmax = vmax;

	// clear tile cache if force redraw
	if (force_redraw) {
		memset(cache->tiles, 0, sizeof(cache->tiles));
		cache->GPLT_mask = 0;
	}

	cache->bg = mapid;
	cache->used = true;

	int uumin = umin & 0x1f8;
	int vvmin = vmin & 0x1f8;
	int uumax = umax & 0x1f8;
	int vvmax = vmax & 0x1f8;

	if ((umax & ~7) - (umin & ~7) >= 512) {
		uumin = 0;
		uumax = 511;
	}
	if ((vmax & ~7) - (vmin & ~7) >= 512) {
		vvmin = 0;
		vvmax = 511;
	}

	bool uwrap = uumin > uumax;
	bool vwrap = vvmin > vvmax;

	int xstart = uwrap ? 0 : uumin;
	int ystart = vwrap ? 0 : vvmin;
	int xend = uwrap ? 511 : uumax;
	int yend = vwrap ? 511 : vvmax;

	u16 *tilemap = (u16 *)(vb_state->V810_DISPLAY_RAM.off + 0x20000 + 8192 * (mapid));
	for (int y = ystart; y <= yend; y += 8) {
		if (vwrap && !(y >= vvmin || y <= vvmax)) continue;
		bool new_row = force_redraw || (old_vmax - old_vmin < 512 && (y < (old_vmin & ~7) || y > old_vmax));
		for (int x = xstart; x <= xend; x += 8) {
			if (uwrap && !(x >= uumin || x <= uumax)) continue;
			uint16_t tile = tilemap[(y << 3) + (x >> 3)];
			uint16_t tileid = tile & 0x07ff;
			tile |= 0x800; // flag to indicate that tile was drawn since last clear

			if (!(new_row || (old_umax - old_umin < 512 && (x < (old_umin & ~7) || x > old_umax))
				|| cache->tiles[(y << 3) + (x >> 3)] != tile
				|| tDSPCACHE.CharacterCache[tileid]
				|| cache->GPLT[tile >> 14] != vb_state->tVIPREG.GPLT[tile >> 14]
			)) continue;
			cache->tiles[(y << 3) + (x >> 3)] = tile;
			cache->GPLT_mask |= 0xff << (tile >> 14);

			short u = (tileid % 32);
			short v = (tileid / 32);

			if (vcur >= vbuf + VBUF_SIZE) {
				dprintf(0, "VBUF OVERRUN!\n");
				break;
			}

			vcur->x = x;
			vcur->y = y;
			vcur->u = u;
			vcur->v = v;
			vcur->palette = tile >> 14;
			vcur++->orient = (tile >> 12) & 3;

			vcount++;
		}
	}
	cache->visible = true;

	if (vcount == 0) {
		// bail
		return 0;
	}

	// set up cache texture
	gpu_target_affine(cache_id);
	gpu_set_tile_offset(0, 0);
	gpu_set_tile_transpose(false);

	gpu_set_opaque(true);
	gpu_draw_tiles(vcur - vbuf - vcount, vcount);
	gpu_set_opaque(false);

	return vcount;
}

static void video_setup_tile_drawing(void) {
    gpu_setup_tile_drawing();
    gpu_set_tile_transpose(true);
}

void video_hard_render(int drawn_fb) {
    gpu_set_scissor(false, 0, 0, 0, 0);
	gpu_target_screen(drawn_fb);

	int start_eye = eye_count == 2 ? 0 : tVBOpt.DEFAULT_EYE;
	int end_eye = start_eye + eye_count;

	for (int i = 0; i < AFFINE_CACHE_SIZE; i++) {
		tileMapCache[i].used = false;
		tileMapCache[i].lumin = tileMapCache[i].umin;
		tileMapCache[i].lumax = tileMapCache[i].umax;
		tileMapCache[i].lvmin = tileMapCache[i].vmin;
		tileMapCache[i].lvmax = tileMapCache[i].vmax;
	}

	gpu_setup_screen(start_eye, end_eye);

	gpu_setup_drawing();

	vcur = vbuf;
	avcur = avbuf;

	video_setup_tile_drawing();

	WORLD *worlds = (WORLD *)(vb_state->V810_DISPLAY_RAM.off + 0x3d800);

	uint8_t object_group_id = 3;

	for (int8_t wrld = 31; wrld >= 0; wrld--) {
		if (worlds[wrld].end)
			break;
		if (worlds[wrld].on == 0)
			continue;
		int vcount = 0;

		if (worlds[wrld].bgm != 3) {
			// background world
			uint8_t mapid = worlds[wrld].bg_map_base;
			uint8_t scx_pow = worlds[wrld].scx;
			uint8_t scy_pow = worlds[wrld].scy;
			uint8_t map_count_pow = scx_pow + scy_pow;
			bool huge_bg = map_count_pow > 3;
			if (huge_bg) map_count_pow = 3;
			uint8_t scx = 1 << scx_pow;
			uint8_t scy = 1 << scy_pow;
			uint8_t map_count = 1 << map_count_pow;
			mapid &= ~(map_count - 1);
			bool over = worlds[wrld].is_over;
			int16_t base_gx = (s16)(worlds[wrld].gx << 6) >> 6;
			int16_t gp = (s16)(worlds[wrld].gp << 6) >> 6;
			int16_t gy = worlds[wrld].gy;
			int16_t base_mx = (s16)(worlds[wrld].mx << 3) >> 3;
			int16_t mp = (s16)(worlds[wrld].mp << 1) >> 1;
			int16_t my = (s16)(worlds[wrld].my << 3) >> 3;
			int16_t w = worlds[wrld].w + 1;
			int16_t h = worlds[wrld].h + 1;
			int16_t over_tile = worlds[wrld].over & 0x7ff;

			// clamp mx/my to dodge gpu inaccuracy
			if (!over) {
			    base_mx = ((base_mx + scx*256) & (scx*512-1)) - scx*256;
				my = ((my + scy*256) & (scy*512-1)) - scy*256;
			}

			u16 *tilemap = (u16 *)(vb_state->V810_DISPLAY_RAM.off + 0x20000);

			if (h == 0) continue;

			// if world is totally offscreen, skip
			// for some reason bound high has some really expensive offscreen worlds
			if (base_gx + abs(gp) + w < 0) continue;
			if (gy + h < 0) continue;
			if (base_gx - abs(gp) >= 384) continue;
			if (gy >= 224) continue;

			if (worlds[wrld].bgm == 0) {
				// normal world
				vertex *vstart = vcur;
				vcount = 0;

				int left_mx = base_mx - abs(mp);
				int right_mx = base_mx + abs(mp);
				int left_gx = base_gx - abs(gp);
				int right_gx = base_gx + abs(gp);

				if (right_gx + w <= 0 || left_gx >= 384) continue;
				if (gy + h <= 0 || gy >= 224) continue;

				int tsx = left_mx >> 3;
				int ty = my >> 3;
				int mapsx = tsx >> 6;
				int mapy = ty >> 6;
				tsx &= 63;
				ty &= 63;
				if (!over) {
					mapsx &= scx - 1;
					mapy &= scy - 1;
				}
				bool over_visible = !over || tileVisible[tilemap[over_tile] & 0x07ff];

				for (int y = gy - (my & 7); y < gy + h; y += 8) {
					if (y >= 224) break;
					if (y > -8 && (over_visible || (mapy & (scy - 1)) == mapy)) {
						int tx = tsx;
						int mapx = mapsx;
						int current_map = mapid + scx * mapy + mapx;
						for (int x = 0; x < 512; x += 8) {
							if (x + left_gx - abs(mp) * 2 - (left_mx & 7) >= 384) break;
							bool use_over = over && ((mapx & (scx - 1)) != mapx || (mapy & (scy - 1)) != mapy);
							uint16_t tile = tilemap[use_over ? over_tile : (64 * 64) * current_map + 64 * ty + tx];
							if (++tx >= 64) {
								tx = 0;
								if ((++mapx & (scx - 1)) == 0 && !over) mapx = 0;
								current_map = mapid + scx * mapy + mapx;
							}
							uint16_t tileid = tile & 0x07ff;
							if (!tileVisible[tileid]) continue;
							short u = (tileid % 32);
							short v = (tileid / 32);

							if (vcur >= vbuf + VBUF_SIZE) {
								dprintf(0, "VBUF OVERRUN!\n");
								break;
							}

							vcur->x = x;
							vcur->y = y;
							vcur->u = u;
							vcur->v = v;
							vcur->palette = tile >> 14;
							vcur++->orient = (tile >> 12) & 3;

							vcount++;
						}
					}
					if (++ty >= 64) {
						ty = 0;
						if (++mapy >= scy && !over) mapy = 0;
					}
				}

				if (vcount != 0) {
					for (int eye = start_eye; eye < end_eye; eye++) {
						if (!(worlds[wrld].on & (2 >> eye)))
							continue;
						int gx = base_gx;
						int mx = base_mx;
						if (eye == 0) {
							gx -= gp;
							mx -= mp;
						} else {
							gx += gp;
							mx += mp;
						}

						if (gx + w <= 0 || gx >= 384) continue;

						int offset_x = gx - mx + (left_mx & ~7);

						gpu_set_tile_offset(offset_x / 256.0, eye);

						// note: transposed
						gpu_set_scissor(true, (gy >= 0 ? gy : 0) + 256 * eye, gx >= 0 ? gx : 0, (gy + h < 256 ? gy + h : 256) + 256 * eye, gx + w);

						gpu_draw_tiles(vstart - vbuf, vcount);

						gpu_set_tile_offset(0, 0);
					}
				}
			} else {
				// hbias or affine world
				u16 param_base = worlds[wrld].param;
				s16 *params = (s16 *)(vb_state->V810_DISPLAY_RAM.off + 0x20000 + param_base * 2);

				int full_w = 512 * scx;
				int full_h = 512 * scy;

				if (avcur + h >= avbuf + AVBUF_SIZE) {
					dprintf(0, "AVBUF OVERRUN!\n");
					continue;
				}

				// initial bounds calculation setup
				int umin, vmin, umax, vmax;
				if (worlds[wrld].bgm == 1) {
					// h-bias
					vmin = my;
					vmax = my + h;
					umin = umax = params[0];
				} else {
					// affine
					umin = umax = params[0] >> 3;
					vmin = vmax = params[2] >> 3;
				}

				// set up vertex buffers
				avertex *current_avbuf = avcur;
				if (worlds[wrld].bgm == 1) {
					// hbias
					for (int y = 0; y < h; y++) {
						avcur->x1 = base_gx;
						avcur->y1 = gy + y;
						avcur->x2 = base_gx + w;
						avcur->y2 = gy + y + gpu_can_chunk();
						// we can do just one pass per bg for repeating multimap
						// because hbias isn't downscaled
						int uleft = base_mx - mp + ((s16)(params[y * 2] << 3) >> 3);
						// Account for hardware flaw that uses OR rather than adding
						// when computing the address of HOFSTR.
						int uright = base_mx + mp + ((s16)(params[y * 2 + !(param_base & 1)] << 3) >> 3);
						if (uleft < umin) umin = uleft;
						if (uright < umin) umin = uright;
						if (uleft + w > umax) umax = uleft + w;
						if (uright + w > umax) umax = uright + w;
						// adjust to the language of affine worlds
						// offset by half a pixel to dodge gpu inaccuracy
						avcur->mx1 = avcur->mx2 = ((uleft < uright ? uright : uleft) << 3) + 4;
						avcur->mp1 = avcur->mp2 = uright - uleft;
						avcur->my1 = avcur->my2 = (my + y) << 3;
						avcur->dx1 = avcur->dx2 = 1 << 9;
						avcur->dy1 = avcur->dy2 = 0;
						avcur->off1 = 0;
						avcur->off2 = w;
						avcur++;
					}
				} else {
					// affine
					for (int y = 0; y < h; y++) {
						s16 mx = params[y * 8 + 0];
						s16 mp = params[y * 8 + 1];
						s16 my = params[y * 8 + 2];
						s32 dx = params[y * 8 + 3];
						s32 dy = params[y * 8 + 4];
						avcur->x1 = base_gx;
						avcur->y1 = gy + y;
						avcur->x2 = base_gx + w;
						avcur->y2 = gy + y + gpu_can_chunk();
						avcur->mx1 = avcur->mx2 = mx;
						avcur->my1 = avcur->my2 = my;
						avcur->dx1 = avcur->dx2 = dx;
						avcur->dy1 = avcur->dy2 = dy;
						avcur->mp1 = avcur->mp2 = mp;
						avcur->off1 = 0;
						avcur->off2 = w;
						#define MINMAX(c,val) \
						    if (c##min > (val)) c##min = (val); \
							if (c##max < (val)) c##max = (val);
						MINMAX(u, (mx) >> 3);
						MINMAX(u, (mx + ((w + abs(mp)) * dx >> 6)) >> 3);
						MINMAX(v, (my) >> 3);
						MINMAX(v, (my + ((w + abs(mp)) * dy >> 6)) >> 3);
						#undef MINMAX
						avcur++;
					}
				}
				if (avcur - avbuf > AVBUF_SIZE) dprintf(0, "AVBUF OVERRUN - %i/%i\n", avcur - avbuf, AVBUF_SIZE);

				// merge rows where possible
				if (gpu_can_chunk()) {
        			avertex *dest = current_avbuf;
                    bool merging = false;
                    int my_off;
                    avertex *cursor = dest;
                    while (++cursor < avcur) {
                        if (
                            cursor == avcur-1 || // last row can bleed, so skip it
                            cursor->mx1 != dest->mx1 ||
                            cursor->mp1 != dest->mp1 ||
                            cursor->dx1 != dest->dx1 ||
                            cursor->dy1 != 0 ||
                            (cursor->my1 >> 12) != (dest->my1 >> 12) // don't merge across maps
                        ) {
                            merging = false;
                            if (++dest != cursor) memcpy(dest, cursor, sizeof(avertex));
                            continue;
                        }
                        if (!merging) {
                            merging = true;
                            my_off = cursor[0].my1 - cursor[-1].my1;
                            // for non-merged my1==my2, otherwise my2 is exclusive, so increment
                            dest->my2 += my_off;
                        } else {
                            if (((dest->my2) >> 3) != (cursor->my1 >> 3)) {
                                merging = false;
                                if (++dest != cursor) memcpy(dest, cursor, sizeof(avertex));
                                continue;
                            }
                        }
                        dest->y2 += 1;
                        dest->my2 += my_off;
                        #undef MOVE_ON
                    }
                    avcur = dest + 1;
    			}

				// post-processing for affine that's already done for hbias
				if (worlds[wrld].bgm == 2) {
    				// clamp coords to dodge gpu inaccuracy
    				if (!over) {
        				for (avertex *av = current_avbuf; av < avcur; av++) {
                            av->mx1 = av->mx2 = ((av->mx1 + scx*256*8) & (scx*512*8-1)) - scx*256*8;
                            int old_my_diff = av->my2 - av->my1;
                            av->my1 = ((av->my1 + scy*256*8) & (scy*512*8-1)) - scy*256*8;
                            av->my2 = av->my1 + old_my_diff;
        				}
    				}
    				// if 1x, offset mx by half a pixel to dodge gpu inaccuracy
    				for (avertex *av = current_avbuf; av < avcur; av++) {
                            if (av->dx1 == (1<<9) && (av->mx1 & 7) == 0) {
                                av->mx1 += 4;
                                av->mx2 += 4;
                            }
    				}
				}

				bool visible[8] = {0};
				for (int sub_bg = 0; sub_bg < map_count; sub_bg++) {
					int sub_u = (sub_bg & (scx - 1)) * 512;
					int sub_v = (sub_bg >> scx_pow) * 512;
					// don't draw offscreen bgmaps
					// with big backgrounds this is too complicated
					if (!huge_bg && (over || map_count == 1)) {
						if (!over) {
							// repeating
							// TODO can this be done faster with maths?
							while (sub_u + 512 > umin) sub_u -= scx * 512;
							while (sub_u + 512 <= umin) sub_u += scx * 512;
							if (sub_u > umax) {
								continue;
							}
							while (sub_v + 512 > vmin) sub_v -= scy * 512;
							while (sub_v + 512 <= vmin) sub_v += scy * 512;
							if (sub_v > vmax) {
								continue;
							}
						} else {
							// not repeating
							if (sub_u > umax || sub_u + 512 < umin || sub_v > vmax || sub_v + 512 < vmin) {
								continue;
							}
						}
					}
					visible[sub_bg] = true;
					vcur += render_affine_cache(mapid + sub_bg, vbuf, vcur, umin, umax, vmin, vmax);
				}

				gpu_target_screen(drawn_fb);
				int on_mask = (~(start_eye + 1) | ~end_eye);
				gpu_draw_affine(&worlds[wrld], current_avbuf, avcur - current_avbuf, umin, vmin, umax, vmax, (worlds[wrld].on & on_mask), drawn_fb, visible);
			}
			video_setup_tile_drawing();
		} else {
			// object world
			gpu_set_scissor(false, 0, 0, 0, 0);
			int start_index = object_group_id == 0 ? 1023 : (vb_state->tVIPREG.SPT[object_group_id - 1]) & 1023;
			int end_index = vb_state->tVIPREG.SPT[object_group_id] & 1023;
			for (int i = end_index; i != start_index; i = (i - 1) & 1023) {
				u16 *obj_ptr = (u16 *)(vb_state->V810_DISPLAY_RAM.off + 0x0003E000 + 8 * i);

				u16 cw3 = obj_ptr[3];
				u16 tileid = cw3 & 0x07ff;
				if (!tileVisible[tileid]) continue;

				u16 base_x = obj_ptr[0];
				u16 cw1 = obj_ptr[1];
				s16 y = *(u8*)&obj_ptr[2];
				if (y > 224) y = (s8)y;

				short u = (tileid % 32);
				short v = (tileid / 32);

				short palette = (cw3 >> 14) | 4;

				s16 jp = (s16)(cw1 << 6) >> 6;

				for (int eye = start_eye; eye < end_eye; eye++) {
					if (!(cw1 & (0x8000 >> eye)))
						continue;
					u16 x = base_x;
					if (eye == 0)
						x -= jp;
					else
						x += jp;

					if (vcur >= vbuf + VBUF_SIZE) {
						dprintf(0, "VBUF OVERRUN!\n");
						break;
					}

					vcur->x = x;
					vcur->y = y + 256 * eye;
					vcur->u = u;
					vcur->v = v;
					vcur->palette = palette;
					vcur++->orient = (cw3 >> 12) & 3;
					vcount++;
				}
			}
			object_group_id = (object_group_id - 1) & 3;

			if (vcur - vbuf > VBUF_SIZE) dprintf(0, "VBUF OVERRUN - %i/%i\n", vcur - vbuf, VBUF_SIZE);
			if (vcount != 0) gpu_draw_tiles(vcur - vbuf - vcount, vcount);
		}
	}

	if (tVBOpt.RENDERMODE == RM_TOCPU) {
		gpu_init_vip_download(start_eye, end_eye, drawn_fb);
	}

	// invalidate any unused bgmaps
	for (int i = 0; i < AFFINE_CACHE_SIZE; i++) {
		if (!tileMapCache[i].used) tileMapCache[i].bg = -1;
		memcpy(tileMapCache[i].GPLT, vb_state->tVIPREG.GPLT, sizeof(vb_state->tVIPREG.GPLT));
	}
}
