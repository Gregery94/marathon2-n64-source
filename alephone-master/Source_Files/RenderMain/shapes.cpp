/*
SHAPES.C

	Copyright (C) 1991-2001 and beyond by Bungie Studios, Inc.
	and the "Aleph One" developers.
 
	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	This license is contained in the file "COPYING",
	which is included with this source code; it is available online at
	http://www.gnu.org/licenses/gpl.html

Saturday, September 4, 1993 9:26:41 AM

Thursday, May 19, 1994 9:06:28 AM
	unification of wall and object shapes complete, new shading table builder.
Wednesday, June 22, 1994 11:55:07 PM
	we now read data from alain’s shape extractor.
Saturday, July 9, 1994 3:22:11 PM
	lightening_table removed; we now build darkening tables on a collection-by-collection basis
	(one 8k darkening table per clut permutation of the given collection)
Monday, October 3, 1994 4:17:15 PM (Jason)
	compressed or uncompressed collection resources
Friday, June 16, 1995 11:34:08 AM  (Jason)
	self-luminescent colors

Jan 30, 2000 (Loren Petrich):
	Changed "new" to "_new" to make data structures more C++-friendly
	Did some typecasts

Feb 3, 2000 (Loren Petrich):
	Changed _collection_madd to _collection_vacbob (later changed all "vacbob"'s to "civilian_fusion"'s)

Feb 4, 2000 (Loren Petrich):
	Changed halt() to assert(false) for better debugging

Feb 12, 2000 (Loren Petrich):
	Set up a fallback strategy for the colors;
	when there are more colors in all the tables than there are in the general color table,
	then look for the nearest one.

Feb 24, 2000 (Loren Petrich):
	Added get_number_of_collection_frames(), so as to assist in wall-texture error checking

Mar 14, 2000 (Loren Petrich):
	Added accessors for number of bitmaps and which bitmap index for a frame index;
	these will be useful for OpenGL rendering

Mar 23, 2000 (Loren Petrich):
	Made infravision tinting more generic and reassignable

Aug 12, 2000 (Loren Petrich):
	Using object-oriented file handler
	
Aug 14, 2000 (Loren Petrich):
	Turned collection and shading-table handles into pointers,
	because handles are needlessly MacOS-specific,
	and because these are variable-format objects.

Aug 26, 2000 (Loren Petrich):
	Moved get_default_shapes_spec() to preprocess_map_mac.c

Sept 2, 2000 (Loren Petrich):
	Added shapes-file unpacking.

Jan 17, 2001 (Loren Petrich):
	Added support for offsets for OpenGL-rendered substitute textures
*/

/*
//gracefully handle out-of-memory conditions when loading shapes.  it will happen.
//get_shape_descriptors() needs to look at high-level instead of low-level shapes when fetching scenery instead of walls/ceilings/floors
//get_shape_information() is called often, and is quite slow
//it is possible to have more than 255 low-level shapes in a collection, which means the existing shape_descriptor is too small
//must build different shading tables for each collection (even in 8-bit, for alternate color tables)
*/

#ifdef A1_N64
extern "C" void sdl_n64_loading(int start, int permille);	// sdl2-n64: loading screen
#endif
#ifdef A1_N64
#include <malloc.h>	// malloc_trim
#endif
#include "cseries.h"
#ifdef A1_N64
extern "C" int n64_low_ram;	// sdl2-n64: no Expansion Pak
#endif
#include "Rasterizer_N64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shell.h"
#include "render.h"
#include "interface.h"
#include "collection_definition.h"
#include "screen.h"
#include "game_errors.h"
#include "FileHandler.h"
#include "progress.h"
#include "images.h"

#include "map.h"

// LP addition: OpenGL support
#include "OGL_Render.h"
#include "OGL_LoadScreen.h"

// LP addition: infravision XML setup needs colors
#include "InfoTree.h"

#include "Packing.h"
#include "SW_Texture_Extras.h"

#include <SDL2/SDL_rwops.h>
#include <memory>
#include <algorithm>

#include "Plugins.h"
#ifdef A1_N64
#include "preferences.h"	// graphics_preferences (HUD on or off)
#include "HUDRenderer.h"	// the interface's shape numbers
#endif

/* ---------- constants */

#define iWHITE 1
#ifdef SCREAMING_METAL
#define iBLACK 255
#else
#define iBLACK 18
#endif

/* each collection has a tint table which (fully) tints the clut of that collection to whatever it
	looks like through the light enhancement goggles */
#define NUMBER_OF_TINT_TABLES 1

// Moved from shapes_macintosh.c:

// Possibly of historical interest:
// #define COLLECTIONS_RESOURCE_BASE 128
// #define COLLECTIONS_RESOURCE_BASE16 1128

enum /* collection status */
{
	markNONE,
	markLOAD= 1,
	markUNLOAD= 2,
	markSTRIP= 4 /* we don’t want bitmaps, just high/low-level shape data */,
	markPATCHED = 8 /* force re-load */
};

enum /* flags */
{
	_collection_is_stripped= 0x0001
};

/* ---------- macros */

// LP: fake portable-files stuff
inline short memory_error() {return 0;}

/* ---------- structures */

/* ---------- globals */

extern SDL_Surface* world_pixels;

#include "shape_definitions.h"

static pixel16 *global_shading_table16= (pixel16 *) NULL;
static pixel32 *global_shading_table32= (pixel32 *) NULL;

short number_of_shading_tables, shading_table_fractional_bits, shading_table_size;

// LP addition: opened-shapes-file object
static OpenedFile ShapesFile;
OpenedResourceFile M1ShapesFile;

static enum {
	M1_SHAPES_VERSION = 1,
	M2_SHAPES_VERSION
} shapes_file_version;

bool shapes_file_is_m1() { return shapes_file_version == M1_SHAPES_VERSION; }
#ifdef A1_N64
// Marathon 1's sets, in Marathon 2's format since the ROM was built (tools/m1_shapes.py:
// rom:/Shapes.shpA): read as Marathon 2's are, though the game is still Marathon 1's
static bool n64_m1_prepared = false;
#endif

/* ---------- private prototypes */

static void update_color_environment(bool is_opengl);
static void color_environment_begin();
static void color_environment_collection(short collection_index, bool is_opengl);
static void color_environment_end();
static short find_or_add_color(struct rgb_color_value *color, struct rgb_color_value *colors, short *color_count, bool update_flags);
static void _change_clut(void (*change_clut_proc)(struct color_table *color_table), struct rgb_color_value *colors, short color_count);

static void build_shading_tables8(struct rgb_color_value *colors, short color_count, pixel8 *shading_tables);
static void build_shading_tables16(struct rgb_color_value *colors, short color_count, pixel16 *shading_tables, byte *remapping_table, bool is_opengl);
static void build_shading_tables32(struct rgb_color_value *colors, short color_count, pixel32 *shading_tables, byte *remapping_table, bool is_opengl);
static void build_global_shading_table16(void);
static void build_global_shading_table32(void);

static bool get_next_color_run(struct rgb_color_value *colors, short color_count, short *start, short *count);
static bool new_color_run(struct rgb_color_value *_new, struct rgb_color_value *last);

static int32 get_shading_table_size(short collection_code);

static void build_collection_tinting_table(struct rgb_color_value *colors, short color_count, short collection_index, bool is_opengl);
static void build_tinting_table8(struct rgb_color_value *colors, short color_count, pixel8 *tint_table, short tint_start, short tint_count);
static void build_tinting_table16(struct rgb_color_value *colors, short color_count, pixel16 *tint_table, struct rgb_color *tint_color);
static void build_tinting_table32(struct rgb_color_value *colors, short color_count, pixel32 *tint_table, struct rgb_color *tint_color, bool is_opengl);

static void precalculate_bit_depth_constants(void);

static bool collection_loaded(struct collection_header *header);
static void unload_collection(struct collection_header *header);
static void unlock_collection(struct collection_header *header);
static void lock_collection(struct collection_header *header);
static bool load_collection(short collection_index, bool strip);

static void shutdown_shape_handler(void);
static void close_shapes_file(void);

// static byte *make_stripped_collection(byte *collection);

/* --------- collection accessor prototypes */

// Modified to return NULL for unloaded collections and out-of-range indices for collection contents.
// This is to allow for more graceful degradation.

static struct collection_header *get_collection_header(short collection_index);
/*static*/ struct collection_definition *get_collection_definition(short collection_index);
static void *get_collection_shading_tables(short collection_index, short clut_index);
static void *get_collection_tint_tables(short collection_index, short tint_index);
static struct rgb_color_value *get_collection_colors(short collection_index, short clut_number);
static struct high_level_shape_definition *get_high_level_shape_definition(short collection_index, short high_level_shape_index);
static struct bitmap_definition *get_bitmap_definition(short collection_index, short bitmap_index);


#include <SDL2/SDL_endian.h>
#include "byte_swapping.h"

/*
 *  Initialize shapes handling
 */

static void initialize_pixmap_handler()
{
	// nothing to do
}


/*
 *  Convert shape to surface
 */

// ZZZ extension: pass out (if non-NULL) a pointer to a block of pixel data -
// caller should free() that storage after freeing the returned surface.
// Only needed for RLE-encoded shapes.
// Note that default arguments are used to make this function
// source-code compatible with existing usage.
// Note also that inShrinkImage currently only applies to RLE shapes.
SDL_Surface *get_shape_surface(int shape, int inCollection, byte** outPointerToPixelData, float inIllumination, bool inShrinkImage)
{
	// Get shape information
	int collection_index = GET_COLLECTION(GET_DESCRIPTOR_COLLECTION(shape));
	int clut_index = GET_COLLECTION_CLUT(GET_DESCRIPTOR_COLLECTION(shape));
	int low_level_shape_index = GET_DESCRIPTOR_SHAPE(shape);
        
        if(inCollection != NONE) {
            collection_index = GET_COLLECTION(inCollection);
            clut_index = GET_COLLECTION_CLUT(inCollection);
            low_level_shape_index = shape;
        }

	struct collection_definition *collection = get_collection_definition(collection_index);
	struct low_level_shape_definition *low_level_shape = get_low_level_shape_definition(collection_index, low_level_shape_index);
	if (!low_level_shape) return NULL;
	struct bitmap_definition *bitmap;
        SDL_Color colors[256];

        if(inIllumination >= 0) {
            assert(inIllumination <= 1.0f);
        
            // ZZZ: get shading tables to use instead of CLUT, if requested
            void*	shading_tables_as_void;
            extended_get_shape_bitmap_and_shading_table(BUILD_COLLECTION(collection_index, clut_index), low_level_shape_index,
                    &bitmap, &shading_tables_as_void, _shading_normal);
            if (!bitmap) return NULL;
            
            switch(bit_depth) {
                case 16:
                {
                    uint16*	shading_tables	= (uint16*) shading_tables_as_void;
                    shading_tables += 256 * (int)(inIllumination * (number_of_shading_tables - 1));
                    
                    // Extract color table - ZZZ change to use shading table rather than CLUT.  Hope it works.

		    SDL_PixelFormat *fmt = &pixel_format_16;
		    for (int i = 0; i < 256; i++) {
			    SDL_GetRGB(shading_tables[i], fmt, &colors[i].r, &colors[i].g, &colors[i].b);
			    colors[i].a = 0xff;
                    }
                }
                break;
                
                case 32:
                {
                    uint32*	shading_tables	= (uint32*) shading_tables_as_void;
                    shading_tables += 256 * (int)(inIllumination * (number_of_shading_tables - 1));
                    
                    // Extract color table - ZZZ change to use shading table rather than CLUT.  Hope it works.
                    for(int i = 0; i < 256; i++) {
                        colors[i].r = RED32(shading_tables[i]);
                        colors[i].g = GREEN32(shading_tables[i]);
                        colors[i].b = BLUE32(shading_tables[i]);
                        colors[i].a = 0xff;
                    }
                }
                break;
                
                default:
                    vhalt("oops, bit_depth not supported for get_shape_surface with illumination\n");
                break;
            }

        } // inIllumination >= 0
        else { // inIllumination < 0
            bitmap = get_bitmap_definition(collection_index, low_level_shape->bitmap_index);
            if(!bitmap) return NULL;
            
            // Extract color table
            int num_colors = collection->color_count - NUMBER_OF_PRIVATE_COLORS;
            rgb_color_value *src_colors = get_collection_colors(collection_index, clut_index);
            if (src_colors) src_colors += NUMBER_OF_PRIVATE_COLORS;
            for (int i=0; i<num_colors && src_colors; i++) {
                    int idx = src_colors[i].value;
                    colors[idx].r = src_colors[i].red >> 8;
                    colors[idx].g = src_colors[i].green >> 8;
                    colors[idx].b = src_colors[i].blue >> 8;
                    colors[idx].a = 0xff;
            }
        } // inIllumination < 0
        
        
	SDL_Surface *s = NULL;
	if (bitmap->bytes_per_row == NONE) {

                // ZZZ: process RLE-encoded shape
                
                // Allocate storage for un-RLE'd pixels
                uint32	theNumberOfStorageBytes = bitmap->width * bitmap->height * sizeof(byte);
                byte*	pixel_storage = (byte*) malloc(theNumberOfStorageBytes);
                memset(pixel_storage, 0, theNumberOfStorageBytes);
                
                // Here, a "run" is a row or column.  An "element" is a single pixel's data.
                // We always go forward through the source data.  Thus, the offsets for where the next run
                // or element goes into the destination data area change depending on the circumstances.
                int16	theNumRuns;
                int16	theDestDataNextRunOffset;
                int16	theDestDataNextElementOffset;

                // Is this row-major or column-major?
                if(bitmap->flags & _COLUMN_ORDER_BIT) {
                    theNumRuns				= bitmap->width;
                    theDestDataNextRunOffset		= (low_level_shape->flags & _X_MIRRORED_BIT) ? -1 : 1;
                    theDestDataNextElementOffset	= (low_level_shape->flags & _Y_MIRRORED_BIT) ? -bitmap->width : bitmap->width;
                }
                else {
                    theNumRuns				= bitmap->height;
                    theDestDataNextElementOffset	= (low_level_shape->flags & _X_MIRRORED_BIT) ? -1 : 1;
                    theDestDataNextRunOffset		= (low_level_shape->flags & _Y_MIRRORED_BIT) ? -bitmap->width : bitmap->width;
                }
                
                // Figure out where our first byte will be written
                byte* theDestDataStartAddress = pixel_storage;
                
                if(low_level_shape->flags & _X_MIRRORED_BIT)
                    theDestDataStartAddress += bitmap->width - 1;
                
                if(low_level_shape->flags & _Y_MIRRORED_BIT)
                    theDestDataStartAddress += bitmap->width * (bitmap->height - 1);
                
                // Walk through runs, un-RLE'ing as we go
                for(int run = 0; run < theNumRuns; run++) {
                    uint16*	theLengthData 					= (uint16*) bitmap->row_addresses[run];
                    uint16	theFirstOpaquePixelElement 			= SDL_SwapBE16(theLengthData[0]);
                    uint16	theFirstTransparentAfterOpaquePixelElement	= SDL_SwapBE16(theLengthData[1]);
                    uint16	theNumberOfOpaquePixels = theFirstTransparentAfterOpaquePixelElement - theFirstOpaquePixelElement;

                    byte*	theOriginalPixelData = (byte*) &theLengthData[2];
                    byte*	theUnpackedPixelData;
                    
                    theUnpackedPixelData = theDestDataStartAddress + run * theDestDataNextRunOffset
                                            + theFirstOpaquePixelElement * theDestDataNextElementOffset;
                    
                    for(int i = 0; i < theNumberOfOpaquePixels; i++) {
                        assert(theUnpackedPixelData >= pixel_storage);
                        assert(theUnpackedPixelData < (pixel_storage + theNumberOfStorageBytes));
                        *theUnpackedPixelData = *theOriginalPixelData;
                        theUnpackedPixelData += theDestDataNextElementOffset;
                        theOriginalPixelData++;
                    }
                }
                
                // Let's shrink the image if the user wants us to.
                // We do this here by discarding every other pixel in each direction.
                // Really, I guess there's probably a library out there that would do nice smoothing
                // for us etc. that we should use here.  I just want to hack something out now and run with it.
                int image_width		= bitmap->width;
                int image_height	= bitmap->height;

                if(inShrinkImage) {
                    int		theLargerWidth		= bitmap->width;
                    int		theLargerHeight		= bitmap->height;
                    byte*	theLargerPixelStorage	= pixel_storage;
                    int		theSmallerWidth		= theLargerWidth / 2 + theLargerWidth % 2;
                    int		theSmallerHeight	= theLargerHeight / 2 + theLargerHeight % 2;
                    byte*	theSmallerPixelStorage	= (byte*) malloc(theSmallerWidth * theSmallerHeight);
                    
                    for(int y = 0; y < theSmallerHeight; y++) {
                        for(int x = 0; x < theSmallerWidth; x++) {
                            theSmallerPixelStorage[y * theSmallerWidth + x] =
                                theLargerPixelStorage[(y * theLargerWidth + x) * 2];
                        }
                    }
                    
                    free(pixel_storage);
                    
                    pixel_storage	= theSmallerPixelStorage;
                    image_width		= theSmallerWidth;
                    image_height	= theSmallerHeight;
                }
                
                // Now we can create a surface from this new storage
		s = SDL_CreateRGBSurfaceFrom(pixel_storage, image_width, image_height, 8, image_width, 0, 0, 0, 0);

                if(s != NULL) {
                    // If caller is not prepared to take this data, it's a coding error.
                    assert(outPointerToPixelData != NULL);
                    *outPointerToPixelData = pixel_storage;

                    // Set color table
                    SDL_SetPaletteColors(s->format->palette, colors, 0, 256);
                    
                    // Set transparent pixel (color #0)
                    SDL_SetColorKey(s, SDL_TRUE, 0);
                }
                
	} else {
		// Row-order shape, we can directly create a surface from it
		if (collection->type == _wall_collection)
		{
			s = SDL_CreateRGBSurfaceFrom(bitmap->row_addresses[0], bitmap->height, bitmap->width, 8, bitmap->bytes_per_row, 0, 0, 0, 0);
		}
		else
		{
			s = SDL_CreateRGBSurfaceFrom(bitmap->row_addresses[0], bitmap->width, bitmap->height, 8, bitmap->bytes_per_row, 0, 0, 0, 0);
		}
                // ZZZ: caller should not dispose of any additional data - just free the surface.
                if(outPointerToPixelData != NULL)
                    *outPointerToPixelData = NULL;

                if(s != NULL) {
                    // Set color table
                    SDL_SetPaletteColors(s->format->palette, colors, 0, 256);
                }
	}

	return s;
}

static void load_collection_definition(collection_definition* cd, SDL_RWops *p)
{
	cd->version = SDL_ReadBE16(p);
	cd->type = SDL_ReadBE16(p);
	cd->flags = SDL_ReadBE16(p);
	cd->color_count = SDL_ReadBE16(p);
	cd->clut_count = SDL_ReadBE16(p);
	cd->color_table_offset = SDL_ReadBE32(p);
	cd->high_level_shape_count = SDL_ReadBE16(p);
	cd->high_level_shape_offset_table_offset = SDL_ReadBE32(p);
	cd->low_level_shape_count = SDL_ReadBE16(p);
	cd->low_level_shape_offset_table_offset = SDL_ReadBE32(p);
	cd->bitmap_count = SDL_ReadBE16(p);
	cd->bitmap_offset_table_offset = SDL_ReadBE32(p);
	cd->pixels_to_world = SDL_ReadBE16(p);
	SDL_ReadBE32(p); // skip size
	SDL_RWseek(p, 253 * sizeof(int16), SEEK_CUR); // unused

	// resize members
	cd->color_tables.resize(cd->clut_count * cd->color_count);
	cd->high_level_shapes.resize(cd->high_level_shape_count);
	cd->low_level_shapes.resize(cd->low_level_shape_count);
	cd->bitmaps.resize(cd->bitmap_count);

}

static void load_clut(rgb_color_value *r, int count, SDL_RWops *p)
{
	for (int i = 0; i < count; i++, r++) 
	{
		SDL_RWread(p, r, 1, 2);
		r->red = SDL_ReadBE16(p);
		r->green = SDL_ReadBE16(p);
		r->blue = SDL_ReadBE16(p);
	}
}

static void load_high_level_shape(std::vector<uint8>& shape, SDL_RWops *p)
{
	int16 type = SDL_ReadBE16(p);
	int16 flags = SDL_ReadBE16(p);
	char name[HIGH_LEVEL_SHAPE_NAME_LENGTH + 2];
	SDL_RWread(p, name, 1, HIGH_LEVEL_SHAPE_NAME_LENGTH + 2);
	int16 number_of_views = SDL_ReadBE16(p);
	int16 frames_per_view = SDL_ReadBE16(p);

	// Convert low-level shape index list
	int num_views;
	switch (number_of_views) {
	case _unanimated:
	case _animated1:
		num_views = 1;
		break;
	case _animated3to4:
	case _animated4:
		num_views = 4;
		break;
	case _animated3to5:
	case _animated5:
		num_views = 5;
		break;
	case _animated2to8:
	case _animated5to8:
	case _animated8:
		num_views = 8;
		break;
	default:
		num_views = number_of_views;
		break;
	}

	shape.resize(sizeof(high_level_shape_definition) + num_views * frames_per_view * sizeof(int16));
		
	high_level_shape_definition *d = (high_level_shape_definition *) &shape[0];
		
	d->type = type;
	d->flags = flags;
	memcpy(d->name, name, HIGH_LEVEL_SHAPE_NAME_LENGTH + 2);
	d->number_of_views = number_of_views;
	d->frames_per_view = frames_per_view;
	d->ticks_per_frame = SDL_ReadBE16(p);
	d->key_frame = SDL_ReadBE16(p);
	d->transfer_mode = SDL_ReadBE16(p);
	d->transfer_mode_period = SDL_ReadBE16(p);
	d->first_frame_sound = SDL_ReadBE16(p);
	d->key_frame_sound = SDL_ReadBE16(p);
	d->last_frame_sound = SDL_ReadBE16(p);
	d->pixels_to_world = SDL_ReadBE16(p);
	d->loop_frame = SDL_ReadBE16(p);
	SDL_RWseek(p, 14 * sizeof(int16), SEEK_CUR);

	// Convert low-level shape index list
	for (int j = 0; j < num_views * d->frames_per_view; j++) {
		d->low_level_shape_indexes[j] = SDL_ReadBE16(p);
	}
}

static void load_low_level_shape(low_level_shape_definition *d, SDL_RWops *p)
{
	d->flags = SDL_ReadBE16(p);
	d->minimum_light_intensity = SDL_ReadBE32(p);
	d->bitmap_index = SDL_ReadBE16(p);
	d->origin_x = SDL_ReadBE16(p);
	d->origin_y = SDL_ReadBE16(p);
	d->key_x = SDL_ReadBE16(p);
	d->key_y = SDL_ReadBE16(p);
	d->world_left = SDL_ReadBE16(p);
	d->world_right = SDL_ReadBE16(p);
	d->world_top = SDL_ReadBE16(p);
	d->world_bottom = SDL_ReadBE16(p);
	d->world_x0 = SDL_ReadBE16(p);
	d->world_y0 = SDL_ReadBE16(p);
	SDL_RWseek(p, 4 * sizeof(int16), SEEK_CUR);
}

static void convert_m1_rle(std::vector<uint8>& bitmap, int scanlines, int scanline_length, SDL_RWops* p)
{
//	std::vector<uint8> bitmap;
	for (int scanline = 0; scanline < scanlines; ++scanline)
	{
		std::vector<uint8> scanline_data(scanline_length + 1);
		uint8* dst = &scanline_data[0];
		uint8* sentry = &scanline_data[scanline_length];

		while (true)
		{
			int16 opcode = SDL_ReadBE16(p);
			if (opcode > 0)
			{
				assert(dst + opcode <= sentry);
				SDL_RWread(p, dst, opcode, 1);
				dst += opcode;
			}
			else if (opcode < 0)
			{
				assert(dst - opcode <= sentry);
				dst -= opcode;
			}
			else
				break;
		}

		assert (dst == sentry);

		// Find M2/oo-format RLE compression;
		// it needs the first nonblank pixel and the last nonblank one + 1
		int16 first = 0;
		int16 last = 0;
		for (int i = 0; i < scanline_length; ++i)
		{
			if (scanline_data[i] != 0)
			{
				first = i;
				break;
			}
		}

		for (int i = scanline_length - 1; i >= 0; --i)
		{
			if (scanline_data[i] != 0)
			{
				last = i + 1;
				break;
			}
		}

		if (last < first) last = first;

		bitmap.push_back(first >> 8);
		bitmap.push_back(first & 0xff);
		bitmap.push_back(last >> 8);
		bitmap.push_back(last & 0xff);
		bitmap.insert(bitmap.end(), &scanline_data[first], &scanline_data[last]);
	}
}

#ifdef A1_N64
// N64: graphics are kept at half resolution (wall textures 128x128 -> 64x64,
// sprites halved), which saves ~1.8 MB of the 8 MB. Each bitmap is read at
// full size into a scratch buffer, then a half-size copy is kept. Sprites are
// placed and sized in world units, so they appear where and as big as before.
static std::vector<uint8> n64_bitmap_scratch;
// set per collection by load_collection: the first-person weapon sprites
// ("weapons in hand") stay full size, as they're always drawn large
static bool n64_halve_bitmaps = true;
// set while loading one bitmap that keeps its full size: control panel
// textures, whose sharper RDP texture is built from the full picture
static bool n64_keep_full_bitmap = false;
#if defined(A1_N64) && defined(N64_RDP)
void n64_for_each_panel_shape(void (*mark)(short collection, short shape));	// devices.cpp
static short n64_collect_coll;
static std::vector<short> n64_collect_shapes;
static void n64_collect_shape(short c, short s) { if (c == n64_collect_coll) n64_collect_shapes.push_back(s); }
#endif
static void load_bitmap_full(std::vector<uint8>& bitmap, SDL_RWops *p, int version);

// The collection being loaded: its colours, for averaging while halving
// sprites (set in load_collection; NULL = keep every other pixel instead)
static const rgb_color_value *n64_halve_colors = NULL;
static int n64_halve_ncolors = 0;
static uint8 *n64_halve_lut = NULL;	// [2][32768]: averaged RGB555 -> palette index, 0 = not yet known

static uint8 n64_nearest_color(int r, int g, int b, bool glowing)
{
	const int key = (glowing ? 32768 : 0) + ((r >> 3) << 10) + ((g >> 3) << 5) + (b >> 3);
	if (n64_halve_lut && n64_halve_lut[key]) return n64_halve_lut[key];
	int best = 0, bd = 1 << 30;
	for (int pass = 0; pass < 2 && !best; pass++)	// the other group if this one is empty
		for (int k = 1; k < n64_halve_ncolors; k++) {
			const rgb_color_value &c = n64_halve_colors[k];
			const bool lum = (c.flags & SELF_LUMINESCENT_COLOR_FLAG) != 0;
			if ((lum == glowing) == (pass == 1)) continue;
			int dr = r - (c.red >> 8), dg = g - (c.green >> 8), db = b - (c.blue >> 8);
			int d = dr * dr + dg * dg + db * db;
			if (d < bd) { bd = d; best = k; }
		}
	if (n64_halve_lut && best) n64_halve_lut[key] = (uint8) best;
	return (uint8) best;
}

// One halved sprite pixel from up to 4 source pixels (0 = transparent): the
// average colour of the solid ones, as the nearest palette colour; glowing
// colours only stand in for glowing colours. Transparent unless at least
// two of the four are solid, so outlines keep their shape.
static uint8 n64_average_pixels(const int *px, int n)
{
	int r = 0, g = 0, b = 0, solid = 0, lum = 0;
	for (int i = 0; i < n; i++) {
		if (px[i] <= 0 || px[i] >= n64_halve_ncolors) continue;
		const rgb_color_value &c = n64_halve_colors[px[i]];
		r += c.red >> 8; g += c.green >> 8; b += c.blue >> 8;
		solid++;
		if (c.flags & SELF_LUMINESCENT_COLOR_FLAG) lum++;
	}
	if (solid < 2) return 0;
	return n64_nearest_color(r / solid, g / solid, b / solid, lum * 2 >= solid);
}

// full is taken over (swapped into out) when the bitmap stays as it is: no copy
static void halve_bitmap(std::vector<uint8>& full, std::vector<uint8>& out)
{
	const bitmap_definition *s = (const bitmap_definition *) &full[0];
	const bool rle = s->bytes_per_row == NONE;
	const bool column_order = (s->flags & _COLUMN_ORDER_BIT) != 0;
	const int rows = column_order ? s->width : s->height;
	const int row_len = column_order ? s->height : s->width;
	// halve RLE sprites, and square 128x128 wall textures (the renderer has a
	// 64x64 path); leave landscapes, interface pictures and odd sizes alone
	const bool halve = s->bit_depth == 8 && rows >= 16 && row_len >= 16 &&
		(rle || (s->width == 128 && s->height == 128 && s->bytes_per_row == row_len));
	if (!halve || !n64_halve_bitmaps || n64_keep_full_bitmap) { out.swap(full); return; }
#ifdef N64_PREHALVED_SPRITES
	if (rle) { out.swap(full); return; }	// already halved in the shapes file (tools/prehalve_shapes.py)
#endif

	const int nrows = rows / 2, nlen = row_len / 2;
	const uint8 *src = &full[0] + sizeof(bitmap_definition) + rows * sizeof(pixel8 *);
	if (rle && n64_halve_colors && n64_halve_ncolors > 1) {
		// averaging: find each source row's run, then build each halved row
		std::vector<int> first(rows), last(rows);
		std::vector<const uint8 *> runp(rows);
		const uint8 *q = src;
		for (int j = 0; j < rows; j++) {
			first[j] = (int16)((q[0] << 8) | q[1]); last[j] = (int16)((q[2] << 8) | q[3]);
			runp[j] = q + 4;
			q += 4 + (last[j] - first[j]);
		}
		auto at = [&](int j, int i) -> int {	// source pixel, 0 if outside the run
			if (j >= rows || i < first[j] || i >= last[j]) return 0;
			return runp[j][i - first[j]];
		};
		std::vector<uint8> body;
		std::vector<int> f2(nrows), l2(nrows);
		std::vector<uint8> line(nlen);
		for (int r2 = 0; r2 < nrows; r2++) {
			const int a = 2 * r2, b = 2 * r2 + 1;
			int lo = nlen, hi = 0;
			for (int i = 0; i < nlen; i++) {
				int px[4] = { at(a, 2 * i), at(a, 2 * i + 1), at(b, 2 * i), at(b, 2 * i + 1) };
				line[i] = n64_average_pixels(px, 4);
				if (line[i]) { if (i < lo) lo = i; hi = i + 1; }
			}
			if (hi <= lo) lo = hi = 0;
			f2[r2] = lo; l2[r2] = hi;
			body.insert(body.end(), line.begin() + lo, line.begin() + hi);
		}
		out.assign(sizeof(bitmap_definition) + nrows * sizeof(pixel8 *) + nrows * 4 + body.size(), 0);
		bitmap_definition *d = (bitmap_definition *) &out[0];
		*d = *s;
		d->width = column_order ? nrows : nlen;
		d->height = column_order ? nlen : nrows;
		d->bytes_per_row = NONE;
		uint8 *c = &out[0] + sizeof(bitmap_definition) + nrows * sizeof(pixel8 *);
		size_t pos = 0;
		for (int r2 = 0; r2 < nrows; r2++) {
			*c++ = (uint8)(f2[r2] >> 8); *c++ = (uint8)f2[r2];
			*c++ = (uint8)(l2[r2] >> 8); *c++ = (uint8)l2[r2];
			for (int i = f2[r2]; i < l2[r2]; i++) *c++ = body[pos++];
		}
		return;
	}
	size_t data = 0;
	if (rle) {
		const uint8 *q = src;
		for (int j = 0; j < rows; j++) {
			int first = (int16)((q[0] << 8) | q[1]), last = (int16)((q[2] << 8) | q[3]);
			if ((j & 1) == 0 && j / 2 < nrows) {
				int f2 = (first + 1) / 2, l2 = (last + 1) / 2;
				if (l2 > nlen) l2 = nlen;
				data += 4 + (l2 > f2 ? l2 - f2 : 0);
			}
			q += 4 + (last - first);
		}
	} else
		data = (size_t)nrows * nlen;

	out.assign(sizeof(bitmap_definition) + nrows * sizeof(pixel8 *) + data, 0);
	bitmap_definition *d = (bitmap_definition *) &out[0];
	*d = *s;
	d->width = column_order ? nrows : nlen;
	d->height = column_order ? nlen : nrows;
	d->bytes_per_row = rle ? NONE : nlen;
	uint8 *c = &out[0] + sizeof(bitmap_definition) + nrows * sizeof(pixel8 *);
	if (rle) {
		const uint8 *q = src;
		for (int j = 0; j < rows; j++) {
			int first = (int16)((q[0] << 8) | q[1]), last = (int16)((q[2] << 8) | q[3]);
			const uint8 *px = q + 4;
			if ((j & 1) == 0 && j / 2 < nrows) {
				int f2 = (first + 1) / 2, l2 = (last + 1) / 2;
				if (l2 > nlen) l2 = nlen;
				if (l2 < f2) l2 = f2;
				*c++ = (uint8)(f2 >> 8); *c++ = (uint8)f2;
				*c++ = (uint8)(l2 >> 8); *c++ = (uint8)l2;
				for (int i = f2; i < l2; i++) *c++ = px[2 * i - first];
			}
			q += 4 + (last - first);
		}
	} else {
		for (int j = 0; j < nrows; j++)
			for (int i = 0; i < nlen; i++)
				*c++ = src[(2 * j) * s->bytes_per_row + 2 * i];
	}
}

static void load_bitmap(std::vector<uint8>& bitmap, SDL_RWops *p, int version)
{
	load_bitmap_full(n64_bitmap_scratch, p, version);
	halve_bitmap(n64_bitmap_scratch, bitmap);
}
static void load_bitmap_full(std::vector<uint8>& bitmap, SDL_RWops *p, int version)
#else
static void load_bitmap(std::vector<uint8>& bitmap, SDL_RWops *p, int version)
#endif
{
	bitmap_definition b;

	// Convert bitmap definition
	b.width = SDL_ReadBE16(p);
	b.height = SDL_ReadBE16(p);
	b.bytes_per_row = SDL_ReadBE16(p);
	b.flags = SDL_ReadBE16(p);
	b.bit_depth = SDL_ReadBE16(p);

	// guess how big to make it
	int rows = (b.flags & _COLUMN_ORDER_BIT) ? b.width : b.height;
	int row_len = (b.flags & _COLUMN_ORDER_BIT) ? b.height : b.width;
		
	SDL_RWseek(p, 16, SEEK_CUR);
		
	// Skip row address pointers
	SDL_RWseek(p, (rows + 1) * sizeof(uint32), SEEK_CUR);

	if (b.bytes_per_row == NONE) 
	{
		if (version == M1_SHAPES_VERSION)
		{
			// make enough room for the definition, then append as we convert RLE
			bitmap.resize(sizeof(bitmap_definition) + rows * sizeof(pixel8*));
		}
		else
		{
			// ugly--figure out how big it's going to be
			
			int32 size = 0;
			for (int j = 0; j < rows; j++) {
				int16 first = SDL_ReadBE16(p);
				int16 last = SDL_ReadBE16(p);
				size += 4;
				SDL_RWseek(p, last - first, SEEK_CUR);
				size += last - first;
			}
			
			bitmap.resize(sizeof(bitmap_definition) + rows * sizeof(pixel8*) + size);
			
			// Now, seek back
			SDL_RWseek(p, -size, SEEK_CUR);
		}
	} 
	else
	{
		bitmap.resize(sizeof(bitmap_definition) + rows * sizeof(pixel8*) + rows * b.bytes_per_row);
	}


	uint8* c = &bitmap[0];
	bitmap_definition *d = (bitmap_definition *) &bitmap[0];
	d->width = b.width;
	d->height = b.height;
	d->bytes_per_row = b.bytes_per_row;
	d->flags = b.flags;
	d->flags &= ~_PATCHED_BIT; // Anvil sets unused flags :( we'll set it later
	d->bit_depth = b.bit_depth;
#ifdef A1_N64
	memset(d->unused, 0, sizeof d->unused);	// (the renderer keeps its texture's number there: Rasterizer_N64.cpp)
#endif
	c += sizeof(bitmap_definition);

	// Skip row address pointers
	c += rows * sizeof(pixel8 *);

	// Copy bitmap data
	if (d->bytes_per_row == NONE) 
	{
		// RLE format

		if (version == M1_SHAPES_VERSION)
		{
			convert_m1_rle(bitmap, rows, row_len, p);
		}
		else
		{
			for (int j = 0; j < rows; j++) {
				int16 first = SDL_ReadBE16(p);
				int16 last = SDL_ReadBE16(p);
				*(c++) = (uint8)(first >> 8);
				*(c++) = (uint8)(first);
				*(c++) = (uint8)(last >> 8);
				*(c++) = (uint8)(last);
				SDL_RWread(p, c, 1, last - first);
				c += last - first;
			}
		}
	} else {
		SDL_RWread(p, c, d->bytes_per_row, rows);
		c += rows * d->bytes_per_row;
	}

}

static void allocate_shading_tables(short collection_index, bool strip)
{
	collection_header *header = get_collection_header(collection_index);
	// Allocate enough space for this collection's shading tables
	if (strip)
		header->shading_tables.clear();
	else {
		collection_definition *definition = get_collection_definition(collection_index);
		header->shading_tables.resize(get_shading_table_size(collection_index) * definition->clut_count + shading_table_size * NUMBER_OF_TINT_TABLES);
	}
}

/*
 *  Load collection
 */

#ifdef A1_N64
// 4 MB: the level area (src/memtrack_n64.c): small blocks made while it's on
// go there, all freed together when the next graphics load starts. On while
// a graphics set is read and made into textures; off (N64ArenaOff) for
// anything that must outlive the level (indexes read once and kept)
extern "C" int n64_level_arena_set(int on);
extern "C" void n64_level_arena_reset(void);
struct N64ArenaOff { int was; N64ArenaOff() : was(n64_level_arena_set(0)) {} ~N64ArenaOff() { n64_level_arena_set(was); } };
struct N64ArenaOn { int was; N64ArenaOn() : was(n64_level_arena_set(n64_low_ram ? 1 : 0)) {} ~N64ArenaOn() { n64_level_arena_set(was); } };
#endif
#if defined(A1_N64) && defined(N64_RDP)
#define N64_NOPIX_BIT 0x0800	// 4 MB: a wall bitmap read without its pixels (its texture is prebuilt)
static void n64_load_prebuilt_index();
static std::map<uint32, uint32> &n64_prebuilt_walls_ref();
// the bitmap's header only (the pixels stay on the cartridge). No table of row
// positions: nothing reads it, and in the level area it stayed until the level's
// end (144 KB on the last level, which then didn't load)
static void n64_load_bitmap_header(std::vector<uint8>& bitmap, SDL_RWops *p)
{
	bitmap_definition b;
	b.width = SDL_ReadBE16(p);
	b.height = SDL_ReadBE16(p);
	b.bytes_per_row = SDL_ReadBE16(p);
	b.flags = SDL_ReadBE16(p);
	b.bit_depth = SDL_ReadBE16(p);
	bitmap.assign(sizeof(bitmap_definition), 0);
	bitmap_definition *d = (bitmap_definition *) &bitmap[0];
	d->width = b.width; d->height = b.height; d->bytes_per_row = b.bytes_per_row;
	d->flags = (b.flags & ~_PATCHED_BIT) | N64_NOPIX_BIT;
	d->bit_depth = b.bit_depth;
	d->row_addresses[0] = calculate_bitmap_origin(d);
	// (row addresses would point past the end: nothing reads them)
}
// a sky read at half size each way, a row at a time (the full picture, 138 KB,
// never in memory); marked N64_HALF_BIT like tools/prehalve_shapes.py's
#define N64_SHAPES_HALF_BIT 0x1000
#ifndef N64_GAME_M1
// 4 MB: the half-size sky's room (34 KB in one piece), kept from before the graphics load (which break memory into pieces) until it's read
static void *n64_sky_room;
static void n64_sky_room_free() { free(n64_sky_room); n64_sky_room = nullptr; }
#endif
static bool n64_load_landscape_half(std::vector<uint8>& bitmap, SDL_RWops *p)
{
	const Sint64 start = SDL_RWtell(p);
	bitmap_definition b;
	b.width = SDL_ReadBE16(p);
	b.height = SDL_ReadBE16(p);
	b.bytes_per_row = SDL_ReadBE16(p);
	b.flags = SDL_ReadBE16(p);
	b.bit_depth = SDL_ReadBE16(p);
	const bool column = (b.flags & _COLUMN_ORDER_BIT) != 0;
	const int rows = column ? b.width : b.height, len = column ? b.height : b.width;
	if (b.bytes_per_row == NONE || b.bytes_per_row < len || (b.flags & N64_SHAPES_HALF_BIT) || rows < 16 || len < 16) {
		SDL_RWseek(p, start, RW_SEEK_SET);
		return false;
	}
	SDL_RWseek(p, 16, RW_SEEK_CUR);
	SDL_RWseek(p, (rows + 1) * sizeof(uint32), RW_SEEK_CUR);
	// (an even number of rows: the pixels then start 8-byte aligned, and the
	// RDP draws from them as they are, with no second copy: build_landscape)
	const int nrows = (rows / 2) & ~1, nlen = (len / 2) & ~7;
#ifndef N64_GAME_M1
	n64_sky_room_free();
#endif
	bitmap.assign(sizeof(bitmap_definition) + nrows * sizeof(pixel8 *) + (size_t) nrows * nlen, 0);
	bitmap_definition *d = (bitmap_definition *) &bitmap[0];
	d->width = column ? nrows : nlen; d->height = column ? nlen : nrows;
	d->bytes_per_row = nlen;
	d->flags = (b.flags & ~_PATCHED_BIT) | N64_SHAPES_HALF_BIT;
	d->bit_depth = b.bit_depth;
	uint8 *c = &bitmap[0] + sizeof(bitmap_definition) + nrows * sizeof(pixel8 *);
	std::vector<uint8> row(b.bytes_per_row);
	for (int j = 0; j < nrows; j++) {
		SDL_RWread(p, &row[0], 1, b.bytes_per_row);
		for (int i = 0; i < nlen; i++) *c++ = row[2 * i];
		SDL_RWseek(p, b.bytes_per_row, RW_SEEK_CUR);	// (the odd row)
	}
	return true;
}
#endif
#ifdef A1_N64
static bool n64_skip_player_bitmaps(short collection_index)
{
	return n64_low_ram && collection_index == _collection_player && dynamic_world && dynamic_world->player_count <= 1;
}
// 4 MB with the HUD off: none of the interface's pictures are used (no
// radar on 4 MB, and the status is plain bars and numbers: sdl2-n64)
static bool n64_skip_interface_bitmaps(short collection_index)
{
	return n64_low_ram && collection_index == _collection_interface && !graphics_preferences->screen_mode.hud;
}
#endif
static bool load_collection(short collection_index, bool strip)
{
#ifdef A1_N64
	// pickups (items) stay full size too, so they read clearly on the floor
	n64_halve_bitmaps = (collection_index != _collection_items);	// (weapons in hand: halved too, full size streamed)
#endif
	SDL_RWops* p;
	std::shared_ptr<SDL_RWops> m1_p; // automatic deallocation
#ifdef A1_N64
	std::unique_ptr<uint8, decltype(&free)> n64_buf(nullptr, free);	// the whole collection, read at once
#endif
	LoadedResource r;
	int32 src_offset;

	collection_header *header = get_collection_header(collection_index);
	
#ifdef A1_N64
	if (shapes_file_version == M1_SHAPES_VERSION && !n64_m1_prepared)
#else
	if (shapes_file_version == M1_SHAPES_VERSION)
#endif
	{
		// Collections are stored in .256 resources
		if (!M1ShapesFile.Get('.', '2', '5', '6', 128 + collection_index, r))
		{
			return false;
		}

		m1_p.reset(SDL_RWFromConstMem(r.GetPointer(), r.GetLength()), SDL_FreeRW);
		p = m1_p.get();
		src_offset = 0;
	}
	else
	{
		// Get offset and length of data in source file from header
		
		if (bit_depth == 8 || header->offset16 == -1) {
			if (header->offset == -1)
			{
				return false;
			}
			src_offset = header->offset;
		} else {
			src_offset = header->offset16;
		}

		p = ShapesFile.GetRWops();
		ShapesFile.SetPosition(0);
		src_offset += SDL_RWtell(p);
#ifdef A1_N64
		// One read of the whole collection, then parse it from memory: the
		// loader's many small seeks and reads (row headers of every sprite,
		// twice) were most of the time spent reading graphics
		if (bit_depth == 8 && header->length > 0 && !n64_low_ram)	// (4 MB: no room for a second copy)
		{
			n64_buf.reset((uint8 *) malloc(header->length));
			if (n64_buf)
			{
				SDL_RWseek(p, src_offset, RW_SEEK_SET);
				if (SDL_RWread(p, n64_buf.get(), 1, header->length) == (size_t) header->length)
				{
					m1_p.reset(SDL_RWFromConstMem(n64_buf.get(), header->length), SDL_FreeRW);
					p = m1_p.get();
					src_offset = 0;
				}
				else
					n64_buf.reset();
			}
		}
#endif
	}

	// Read collection definition
	std::unique_ptr<collection_definition> cd(new collection_definition);
	SDL_RWseek(p, src_offset, RW_SEEK_SET);
	load_collection_definition(cd.get(), p);
	header->status &= ~markPATCHED;

	// Convert CLUTS
	if (cd->clut_count && cd->color_count) {
		SDL_RWseek(p, src_offset + cd->color_table_offset, RW_SEEK_SET);
		load_clut(&cd->color_tables[0], cd->clut_count * cd->color_count, p);
	}

	// Convert high-level shape definitions
	if (cd->high_level_shape_count) {
		SDL_RWseek(p, src_offset + cd->high_level_shape_offset_table_offset, RW_SEEK_SET);
		std::vector<uint32> t(cd->high_level_shape_count);
		SDL_RWread(p, &t[0], sizeof(uint32), cd->high_level_shape_count);
		byte_swap_memory(&t[0], _4byte, cd->high_level_shape_count);

		for (int i = 0; i < cd->high_level_shape_count; i++) {
			SDL_RWseek(p, src_offset + t[i], RW_SEEK_SET);
			load_high_level_shape(cd->high_level_shapes[i], p);
		}
	}

	// Convert low-level shape definitions
	if (cd->low_level_shape_count) {
		SDL_RWseek(p, src_offset + cd->low_level_shape_offset_table_offset, RW_SEEK_SET);
		std::vector<uint32> t(cd->low_level_shape_count);
		SDL_RWread(p, &t[0], sizeof(uint32), cd->low_level_shape_count);
		byte_swap_memory(&t[0], _4byte, cd->low_level_shape_count);

		for (int i = 0; i < cd->low_level_shape_count; i++) {
			SDL_RWseek(p, src_offset + t[i], RW_SEEK_SET);
			load_low_level_shape(&cd->low_level_shapes[i], p);
		}
	}

	// Convert bitmap definitions
	if (cd->bitmap_count) {
		SDL_RWseek(p, src_offset + cd->bitmap_offset_table_offset, RW_SEEK_SET);
		std::vector<uint32> t(cd->bitmap_count);
		SDL_RWread(p, &t[0], sizeof(uint32), cd->bitmap_count);
		byte_swap_memory(&t[0], _4byte, cd->bitmap_count);

#if defined(A1_N64) && defined(N64_RDP)
		if (n64_low_ram && cd->type == _wall_collection) n64_load_prebuilt_index();
		// control panels in this level that use this collection: their
		// bitmaps (low-level shapes are loaded already) stay full size
		std::vector<bool> n64_keep(cd->bitmap_count, false);
		n64_collect_coll = collection_index;
		std::vector<short>().swap(n64_collect_shapes);	// (not just emptied: its old block may be the last level's area)
		n64_for_each_panel_shape(n64_collect_shape);
		for (short sh : n64_collect_shapes)
			if (sh >= 0 && sh < (short) cd->low_level_shapes.size()) {
				short bi = cd->low_level_shapes[sh].bitmap_index;
				if (bi >= 0 && bi < cd->bitmap_count) n64_keep[bi] = !n64_low_ram;	// (4 MB: panels are small too)
			}
#endif
#ifdef A1_N64
		// 4 MB: the weapons' reload frames (no reload animations then:
		// weapons.cpp) aren't loaded, but for pictures other animations use
		std::vector<bool> n64_reload_only(cd->bitmap_count, false);
		if (n64_low_ram && collection_index == _collection_weapons_in_hand) {
			extern void n64_weapon_reload_shapes(short collection, std::vector<short> &out);
			std::vector<short> reload;
			n64_weapon_reload_shapes(collection_index, reload);
			std::vector<bool> used_else(cd->bitmap_count, false);
			for (int h = 0; h < (int) cd->high_level_shapes.size(); h++) {
				if (cd->high_level_shapes[h].empty()) continue;
				const high_level_shape_definition *hl = (const high_level_shape_definition *) &cd->high_level_shapes[h][0];
				const bool is_reload = std::find(reload.begin(), reload.end(), (short) h) != reload.end();
				const int n = (int) ((cd->high_level_shapes[h].size() - sizeof(high_level_shape_definition)) / sizeof(int16));
				for (int k = 0; k < n; k++) {
					const short ll = hl->low_level_shape_indexes[k];
					if (ll < 0 || ll >= (short) cd->low_level_shapes.size()) continue;
					const short bi = cd->low_level_shapes[ll].bitmap_index;
					if (bi < 0 || bi >= cd->bitmap_count) continue;
					if (is_reload) n64_reload_only[bi] = true; else used_else[bi] = true;
				}
			}
			for (int b = 0; b < cd->bitmap_count; b++) if (used_else[b]) n64_reload_only[b] = false;
		}
		std::vector<bool> n64_iface_keep(cd->bitmap_count, false);
#ifdef N64_GAME_M1
		// (but the logo a terminal opens with: computer_interface.cpp's MARATHON_LOGON_SHAPE)
		if (collection_index == _collection_interface && cd->low_level_shapes.size() > 44) {
			const short bi = cd->low_level_shapes[44].bitmap_index;
			if (bi >= 0 && bi < cd->bitmap_count) n64_iface_keep[bi] = true;
		}
#endif
#endif
#ifdef A1_N64
		// colours for averaging while halving sprites (see halve_bitmap)
		if (cd->color_count > 1 && !cd->color_tables.empty()) {
			n64_halve_colors = &cd->color_tables[0];
			n64_halve_ncolors = cd->color_count;
			n64_halve_lut = n64_low_ram ? NULL : (uint8 *) calloc(2 * 32768, 1);	// optional: only speeds it up
		}
#endif
		for (int i = 0; i < cd->bitmap_count; i++) {
			SDL_RWseek(p, src_offset + t[i], RW_SEEK_SET);
#if defined(A1_N64) && defined(N64_RDP)
			n64_keep_full_bitmap = n64_keep[i];
#endif
#ifdef A1_N64
#if defined(N64_RDP)
			extern bool n64_sprite_low_streams(short collection, short bitmap);	// Rasterizer_N64.cpp
			if (n64_low_ram && n64_sprite_low_streams(collection_index, (short) i))
				n64_load_bitmap_header(cd->bitmaps[i], p);	// 4 MB: a sprite streamed from the cartridge: no pixels here
			else if (n64_low_ram && cd->type == _wall_collection && !n64_keep[i] &&
			    n64_prebuilt_walls_ref().count(((uint32) collection_index << 16) | (uint32) i))
				n64_load_bitmap_header(cd->bitmaps[i], p);	// 4 MB: its texture comes ready-made
			else
#endif
			if (n64_low_ram && collection_index >= _collection_landscape1 && collection_index <= _collection_landscape4 &&
			    n64_load_landscape_half(cd->bitmaps[i], p))
				;	// 4 MB: the sky at half size, read a row at a time (the full one never in memory)
			else
			if (n64_skip_player_bitmaps(collection_index) || (n64_skip_interface_bitmaps(collection_index) && !n64_iface_keep[i]) || n64_reload_only[i])
			{	// 4 MB, one player: the marine's sprites are never on screen, so
				// each is a blank 1x1 (the shapes and animations stay: the
				// game logic times the player's actions by them)
				std::vector<uint8> &v = cd->bitmaps[i];
				v.assign(sizeof(bitmap_definition) + sizeof(pixel8 *) + 4, 0);
				bitmap_definition *d = (bitmap_definition *) &v[0];
				d->width = d->height = 1;
				d->bytes_per_row = NONE;
				d->flags = _COLUMN_ORDER_BIT;
				d->bit_depth = 8;
				d->row_addresses[0] = calculate_bitmap_origin(d);
				precalculate_bitmap_row_addresses(d);
			}
			else
#endif
			{
#ifdef A1_N64
				N64ArenaOff full;	// (the full pictures are thrown away once they're textures: not in the level area)
#endif
#ifdef A1_N64
				load_bitmap(cd->bitmaps[i], p, n64_m1_prepared ? M2_SHAPES_VERSION : shapes_file_version);
#else
				load_bitmap(cd->bitmaps[i], p, shapes_file_version);
#endif
			}
#ifdef A1_N64
			n64_keep_full_bitmap = false;
#endif
		}
#ifdef A1_N64
		free(n64_halve_lut);
		n64_halve_lut = NULL; n64_halve_colors = NULL; n64_halve_ncolors = 0;
#endif
	}

	header->collection = cd.release();
	
	if (strip) {
		//!! don't know what to do
		fprintf(stderr, "Stripped shapes not implemented\n");
		abort();
	}

	allocate_shading_tables(collection_index, strip);
	
	if (header->shading_tables.empty()) {
		delete header->collection;
		header->collection = NULL;
		return false;
	}

	// Everything OK
	return true;
}	
			

/*
 *  Unload collection
 */

static void unload_collection(struct collection_header *header)
{
	assert(header->collection);
	delete header->collection;
#ifdef A1_N64
	std::vector<byte>().swap(header->shading_tables);	// (given back, not just emptied: it may be in the level area)
#else
	header->shading_tables.clear();
#endif
	header->collection = NULL;
}

#define ENDC_TAG FOUR_CHARS_TO_INT('e', 'n', 'd', 'c')
#define CLDF_TAG FOUR_CHARS_TO_INT('c', 'l', 'd', 'f')
#define HLSH_TAG FOUR_CHARS_TO_INT('h', 'l', 's', 'h')
#define LLSH_TAG FOUR_CHARS_TO_INT('l', 'l', 's', 'h')
#define BMAP_TAG FOUR_CHARS_TO_INT('b', 'm', 'a', 'p')
#define CTAB_TAG FOUR_CHARS_TO_INT('c', 't', 'a', 'b')

std::vector<uint8> shapes_patch;
void set_shapes_patch_data(uint8 *data, size_t length)
{
	if (!length) 
	{
		shapes_patch.clear();
	}
	else
	{
		shapes_patch.resize(length);
		memcpy(&shapes_patch[0], data, length);
	}
}

uint8* get_shapes_patch_data(size_t &length)
{
	length = shapes_patch.size();
	return length ? &shapes_patch[0] : 0;
}

void load_shapes_patch(SDL_RWops *p, bool override_replacements)
{
	std::vector<int16> color_counts(MAXIMUM_COLLECTIONS);
	int32 start = SDL_RWtell(p);
	SDL_RWseek(p, 0, SEEK_END);
	int32 end = SDL_RWtell(p);

	SDL_RWseek(p, start, SEEK_SET);
	
	bool done = false;
	while (!done)
	{
		// is there more data to read?
		if (SDL_RWtell(p) < end)
		{
			int32 collection_index = SDL_ReadBE32(p);
			int32 patch_bit_depth = SDL_ReadBE32(p);

			bool collection_end = false;
			while (!collection_end)
			{
				// read a tag
				int32 tag = SDL_ReadBE32(p);
				if (tag == ENDC_TAG) 
				{
					collection_end = true;
				}
				else if (tag == CLDF_TAG)
				{
					// a collection follows directly
					collection_header *header = get_collection_header(collection_index);
					if (collection_loaded(header) && patch_bit_depth == 8)
					{
						load_collection_definition(header->collection, p);
						color_counts[collection_index] = header->collection->color_count;
						allocate_shading_tables(collection_index, false);
						header->status|=markPATCHED;

					} else {
						// get the color count (it's the only way to skip the CTAB_TAG
						SDL_RWseek(p, 6, SEEK_CUR);
						color_counts[collection_index] = SDL_ReadBE16(p);
						SDL_RWseek(p, 544 - 8, SEEK_CUR);
					}
				} 
				else if (tag == HLSH_TAG)
				{
					collection_definition *cd = get_collection_definition(collection_index);
					int32 high_level_shape_index = SDL_ReadBE32(p);
					int32 size = SDL_ReadBE32(p);
					int32 pos = SDL_RWtell(p);
					if (cd && patch_bit_depth == 8 && high_level_shape_index < cd->high_level_shapes.size())
					{
						load_high_level_shape(cd->high_level_shapes[high_level_shape_index], p);
						SDL_RWseek(p, pos + size, SEEK_SET);
						
					}
					else
					{
						SDL_RWseek(p, size, SEEK_CUR);
					}
				}
				else if (tag == LLSH_TAG)
				{
					collection_definition *cd = get_collection_definition(collection_index);
					int32 low_level_shape_index = SDL_ReadBE32(p);
					if (cd && patch_bit_depth == 8 && low_level_shape_index < cd->low_level_shapes.size())
					{
						load_low_level_shape(&cd->low_level_shapes[low_level_shape_index], p);
					}
					else
					{
						SDL_RWseek(p, 36, SEEK_CUR);
					}
				} 
				else if (tag == BMAP_TAG)
				{
					collection_definition *cd = get_collection_definition(collection_index);
					int32 bitmap_index = SDL_ReadBE32(p);
					int32 size = SDL_ReadBE32(p);
					if (cd && patch_bit_depth == 8 && bitmap_index < cd->bitmaps.size())
					{
						load_bitmap(cd->bitmaps[bitmap_index], p, M2_SHAPES_VERSION);
						if (override_replacements)
						{
							get_bitmap_definition(collection_index, bitmap_index)->flags |= _PATCHED_BIT;
						}
					}
					else
					{
						SDL_RWseek(p, size, SEEK_CUR);
					}
				}
				else if (tag == CTAB_TAG)
				{
					collection_definition *cd = get_collection_definition(collection_index);
					int32 color_table_index = SDL_ReadBE32(p);
					if (cd && patch_bit_depth == 8 && (color_table_index * cd->color_count < cd->color_tables.size())) 
					{
						load_clut(&cd->color_tables[color_table_index], cd->color_count, p);
					}
					else
					{
						SDL_RWseek(p, color_counts[collection_index] * sizeof(rgb_color_value), SEEK_CUR);
					}
				}
				else
				{
					fprintf(stderr, "Unrecognized tag in patch file '%c%c%c%c'\n %x", tag >> 24, tag >> 16, tag >> 8, tag, tag);
				}
			}
					

		} else {
			done = true;
		}
	}

	
}

/* ---------- code */

/* --------- private code */

void initialize_shape_handler()
{
	// M1 uses the resource fork, but M2 and Moo use the data fork

	FileSpecifier File;
	get_default_shapes_spec(File);
	open_shapes_file(File);
	if (!ShapesFile.IsOpen() && !M1ShapesFile.IsOpen())
		alert_bad_extra_file(ShapesFile.GetError());
	else
		atexit(shutdown_shape_handler);
	
	initialize_pixmap_handler();
}

void open_shapes_file(FileSpecifier& File)
{
	bool m1_loaded = false;
#ifdef N64_GAME_M1
	FileSpecifier Prepared("rom:/Shapes.shpA");
	n64_m1_prepared = Prepared.Exists();
	FileSpecifier &Sets = n64_m1_prepared ? Prepared : File;
#else
	FileSpecifier &Sets = File;
#endif
	if (File.Open(M1ShapesFile) && M1ShapesFile.Check('.','2','5','6',128))
	{
		shapes_file_version = M1_SHAPES_VERSION;
		m1_loaded = true;
	}
	else
	{
		M1ShapesFile.Close();
	}
	
	if (!m1_loaded && Sets.Open(ShapesFile))
	{
		shapes_file_version = M2_SHAPES_VERSION;
#ifdef A1_N64
		if (n64_m1_prepared) shapes_file_version = M1_SHAPES_VERSION;
#endif
		// Load the collection headers;
		// need a buffer for the packed data
		int Size = MAXIMUM_COLLECTIONS*SIZEOF_collection_header;
		byte *CollHdrStream = new byte[Size];
		if (!ShapesFile.Read(Size,CollHdrStream))
		{
			ShapesFile.Close();
			delete []CollHdrStream;
			return;
		}
		
		// Unpack them
		uint8 *S = CollHdrStream;
		int Count = MAXIMUM_COLLECTIONS;
		collection_header* ObjPtr = collection_headers;
		
		for (int k = 0; k < Count; k++, ObjPtr++)
		{
			StreamToValue(S,ObjPtr->status);
			StreamToValue(S,ObjPtr->flags);
			
			StreamToValue(S,ObjPtr->offset);
			StreamToValue(S,ObjPtr->length);
			StreamToValue(S,ObjPtr->offset16);
			StreamToValue(S,ObjPtr->length16);
			
			S += 6*2;
			
			ObjPtr->collection = NULL;	// so unloading can work properly
			ObjPtr->shading_tables.clear();	// so unloading can work properly
		}
		
		assert((S - CollHdrStream) == Count*SIZEOF_collection_header);
		
		delete []CollHdrStream;
		
	}
	set_shapes_images_file(File);
}

static void close_shapes_file(void)
{
#ifdef A1_N64
	if (shapes_file_version == M1_SHAPES_VERSION && !n64_m1_prepared)
#else
	if (shapes_file_version == M1_SHAPES_VERSION)
#endif
	{
		M1ShapesFile.Close();
	}
	else
	{
		ShapesFile.Close();
	}
}

static void shutdown_shape_handler(void)
{
	close_shapes_file();
}


static bool collection_loaded(
	struct collection_header *header)
{
	return header->collection ? true : false;
}

bool collection_loaded(short collection_index)
{
	collection_header *header = get_collection_header(collection_index);
	return collection_loaded(header);
}

bool can_load_collection(short collection_index)
{
	if (collection_index >= 0 && collection_index < NUMBER_OF_COLLECTIONS)
	{
		collection_header* header = get_collection_header(collection_index);
		if (header) {
			return (header->offset != -1 || header->offset16 != -1);
		}
	}

	return false;
}

static void lock_collection(
	struct collection_header *header)
{
	// nothing to do
}

static void unlock_collection(
	struct collection_header *header)
{
	// nothing to do
}


#if defined(A1_N64) && defined(N64_RDP)
void n64_rdp_sync();	// Rasterizer_N64.cpp
#endif
void unload_all_collections(
	void)
{
	struct collection_header *header;
	short collection_index;
	
#if defined(A1_N64) && defined(N64_RDP)
	n64_rdp_sync();	// (the last frame may still be drawing its sky from these very pixels)
#endif
	for (collection_index= 0, header= collection_headers; collection_index<MAXIMUM_COLLECTIONS; ++collection_index, ++header)
	{
		if (collection_loaded(header))
		{
			unload_collection(header);
		}
		OGL_UnloadModelsImages(collection_index);
	}
}

void mark_collection(
	short collection_code,
	bool loading)
{
	if (collection_code!=NONE)
	{
		short collection_index= GET_COLLECTION(collection_code);
	
		assert(collection_index>=0&&collection_index<MAXIMUM_COLLECTIONS);
		collection_headers[collection_index].status|= loading ? markLOAD : markUNLOAD;
	}
}

void strip_collection(
	short collection_code)
{
	if (collection_code!=NONE)
	{
		short collection_index= GET_COLLECTION(collection_code);
	
		assert(collection_index>=0&&collection_index<MAXIMUM_COLLECTIONS);
		collection_headers[collection_index].status|= markSTRIP;
	}
}

/* returns count, doesn’t fill NULL buffer */
short get_shape_descriptors(
	short shape_type,
	shape_descriptor *buffer)
{
	short collection_index, low_level_shape_index;
	short appropriate_type;
	short count;
	
	switch (shape_type)
	{
		case _wall_shape: appropriate_type= _wall_collection; break;
		case _floor_or_ceiling_shape: appropriate_type= _wall_collection; break;
		default:
			assert(false);
			break;
	}

	count= 0;
	for (collection_index=0;collection_index<MAXIMUM_COLLECTIONS;++collection_index)
	{
		struct collection_definition *collection= get_collection_definition(collection_index);
		// Skip over nonexistent collections, frames, and bitmaps.
		if (!collection) continue;
		
		if (collection&&collection->type==appropriate_type)
		{
			for (low_level_shape_index=0;low_level_shape_index<collection->low_level_shape_count;++low_level_shape_index)
			{
				struct low_level_shape_definition *low_level_shape= get_low_level_shape_definition(collection_index, low_level_shape_index);
				if (!low_level_shape) continue;
				struct bitmap_definition *bitmap= get_bitmap_definition(collection_index, low_level_shape->bitmap_index);
				if (!bitmap) continue;
				
				count+= collection->clut_count;
				if (buffer)
				{
					short clut;
				
					for (clut=0;clut<collection->clut_count;++clut)
					{
						*buffer++= BUILD_DESCRIPTOR(BUILD_COLLECTION(collection_index, clut), low_level_shape_index);
					}
				}
			}
		}
	}
	
	return count;
}

void extended_get_shape_bitmap_and_shading_table(
	short collection_code,
	short low_level_shape_index,
	struct bitmap_definition **bitmap,
	void **shading_tables,
	short shading_mode)
{
//	if (collection_code==_collection_marathon_control_panels) collection_code= 30, low_level_shape_index= 0;
	short collection_index= GET_COLLECTION(collection_code);
	short clut_index= GET_COLLECTION_CLUT(collection_code);
	
	// Forget about it if some one managed to call us with the NONE value
	assert(!(clut_index+1 == MAXIMUM_CLUTS_PER_COLLECTION &&
		collection_index+1 == MAXIMUM_COLLECTIONS &&
		low_level_shape_index+1 == MAXIMUM_SHAPES_PER_COLLECTION));
	
	struct low_level_shape_definition *low_level_shape= get_low_level_shape_definition(collection_index, low_level_shape_index);
	// Return NULL pointers for bitmap and shading table if the frame does not exist
	if (!low_level_shape)
	{
		*bitmap = NULL;
		if (shading_tables) *shading_tables = NULL;
		return;
	}
	
	if (bitmap) *bitmap= get_bitmap_definition(collection_index, low_level_shape->bitmap_index);
	if (shading_tables)
	{
		switch (shading_mode)
		{
			case _shading_normal:
				*shading_tables= get_collection_shading_tables(collection_index, clut_index);
				break;
			case _shading_infravision:
				*shading_tables= get_collection_tint_tables(collection_index, 0);
				break;
			
			default:
				assert(false);
				break;
		}
	}
}

struct shape_information_data *extended_get_shape_information(
	short collection_code,
	short low_level_shape_index)
{
if((GET_COLLECTION(collection_code) < 0) || (GET_COLLECTION(collection_code) >= NUMBER_OF_COLLECTIONS)) return NULL;    if(low_level_shape_index < 0) return NULL;
	short collection_index= GET_COLLECTION(collection_code);
	struct low_level_shape_definition *low_level_shape;

	low_level_shape= get_low_level_shape_definition(collection_index, low_level_shape_index);
	return (struct shape_information_data *) low_level_shape;
}

void process_collection_sounds(
	short collection_code,
	void (*process_sound)(short sound_index))
{
	short collection_index= GET_COLLECTION(collection_code);
	struct collection_definition *collection= get_collection_definition(collection_index);
	// Skip over processing unloaded collections and sequences
	if (!collection) return;
	
	short high_level_shape_index;
	
	for (high_level_shape_index= 0; high_level_shape_index<collection->high_level_shape_count; ++high_level_shape_index)
	{
		struct high_level_shape_definition *high_level_shape= get_high_level_shape_definition(collection_index, high_level_shape_index);
		if (!high_level_shape) return;
		
		process_sound(high_level_shape->first_frame_sound);
		process_sound(high_level_shape->key_frame_sound);
		process_sound(high_level_shape->last_frame_sound);
	}
}

struct shape_animation_data *get_shape_animation_data(
	shape_descriptor shape)
{
	short collection_index, high_level_shape_index;
	struct high_level_shape_definition *high_level_shape;

	collection_index= GET_COLLECTION(GET_DESCRIPTOR_COLLECTION(shape));
	high_level_shape_index= GET_DESCRIPTOR_SHAPE(shape);
	high_level_shape= get_high_level_shape_definition(collection_index, high_level_shape_index);
	if (!high_level_shape) return NULL;
	
	return (struct shape_animation_data *) &high_level_shape->number_of_views;
}

void *get_global_shading_table(
	void)
{
	void *shading_table= (void *) NULL;

	switch (bit_depth)
	{
		case 8:
		{
			/* return the last shading_table calculated */
			short collection_index;
		
			for (collection_index=MAXIMUM_COLLECTIONS-1;collection_index>=0;--collection_index)
			{
				struct collection_definition *collection= get_collection_definition(collection_index);
				
				if (collection)
				{
					shading_table= get_collection_shading_tables(collection_index, 0);
					break;
				}
			}
			
			break;
		}
		
		case 16:
			build_global_shading_table16();
			shading_table= global_shading_table16;
			break;
		
		case 32:
			build_global_shading_table32();
			shading_table= global_shading_table32;
			break;
		
		default:
			assert(false);
			break;
	}
	assert(shading_table);
	
	return shading_table;
}

#if defined(A1_N64) && defined(N64_RDP)
static struct color_table n64_level_palette;	// set by update_color_environment

// Builds the RDP's textures from every loaded collection's (remapped) bitmaps,
// then shrinks each bitmap to a stub: header, row pointers and, for RLE
// shapes, empty columns, which is all the rest of Aleph One reads once the
// RDP draws the view. The interface collection is left as it is.
static std::vector<std::pair<short, short> > n64_panel_shapes;
static void n64_mark_panel(short c, short s) { n64_panel_shapes.push_back(std::make_pair(c, s)); }
#include <map>
// Wall textures made at build time (rom:/Walls.n64w, tools/prehalve_shapes.py):
// an index of (collection, bitmap) -> file offset, read once
static std::map<uint32, uint32> n64_prebuilt_walls;
static std::map<uint32, uint32> &n64_prebuilt_walls_ref() { return n64_prebuilt_walls; }
static bool n64_prebuilt_loaded = false;
static uint8 n64_remap[MAXIMUM_COLLECTIONS][256];	// collection colour -> level palette (update_color_environment)
#define N64W_ENTRY (6 + 32 + 512 + 2048)
// control panels' full-colour versions (rom:/Walls.rgb): (collection, bitmap) -> offset
static std::map<uint32, uint32> n64_rgba_walls;
#define N6RG_ENTRY (4 + 136 * 65)
static void n64_load_rgba_index()
{
	SDL_RWops *f = SDL_RWFromFile("rom:/Walls.rgb", "rb");
	if (!f) return;
	uint8 h[6];
	if (SDL_RWread(f, h, 1, 6) == 6 && !memcmp(h, "N6RG", 4)) {
		int n = (h[4] << 8) | h[5];
		for (int i = 0; i < n; i++) {
			uint32 at = 6 + (uint32) i * N6RG_ENTRY;
			uint8 e[4];
			SDL_RWseek(f, at, RW_SEEK_SET);
			if (SDL_RWread(f, e, 1, 4) != 4) break;
			n64_rgba_walls[((uint32) e[0] << 16) | ((e[2] << 8) | e[3])] = at + 4;
		}
	}
	SDL_RWclose(f);
}
// every wall and floor texture at 64x64 (16 colours, 2 KB: still one texture
// load) in single player; with several players (co-op, versus: 2-4 views to
// draw, and less memory to spare) 32x32, except for control panels and
// glowing textures. Decided as each level loads (the players exist by then).
// 8 MB: it's the views that count, so one person against computer players has
// the 64x64 ones too (the user's wish).
extern "C" int n64_view_count(void);	// src/bots_n64.cpp
#define N64_WALLS_64 (!dynamic_world || (n64_low_ram ? dynamic_world->player_count : n64_view_count()) <= 1)
// control panels at full size (rom:/Walls.ci8): (collection, bitmap) -> offset
static std::map<uint32, uint32> n64_full_walls;
#define N6C8_SIZE (136 * 129)
static void n64_load_full_index()
{
	SDL_RWops *f = SDL_RWFromFile("rom:/Walls.ci8", "rb");
	if (!f) return;
	uint8 h[6];
	if (SDL_RWread(f, h, 1, 6) == 6 && !memcmp(h, "N6C8", 4)) {
		int n = (h[4] << 8) | h[5];
		for (int i = 0; i < n; i++) {
			uint32 at = 6 + (uint32) i * (4 + N6C8_SIZE);
			uint8 e[4];
			SDL_RWseek(f, at, RW_SEEK_SET);
			if (SDL_RWread(f, e, 1, 4) != 4) break;
			n64_full_walls[((uint32) e[0] << 16) | ((e[2] << 8) | e[3])] = at + 4;
		}
	}
	SDL_RWclose(f);
}
void n64_forget_wall_index()	// a game has ended (interface.cpp): read again at the next level
{
	n64_prebuilt_walls.clear(); n64_rgba_walls.clear(); n64_full_walls.clear();
	n64_prebuilt_loaded = false;
	std::vector<std::pair<short, short> >().swap(n64_panel_shapes);
}
static void n64_load_prebuilt_index()
{
	if (n64_prebuilt_loaded) return;
	N64ArenaOff keep;	// (read once, kept for good: not in the level area)
	n64_prebuilt_loaded = true;
	n64_load_rgba_index();
	n64_load_full_index();
	SDL_RWops *f = SDL_RWFromFile("rom:/Walls.n64w", "rb");
	if (!f) return;
	uint8 h[6];
	if (SDL_RWread(f, h, 1, 6) == 6 && !memcmp(h, "N64W", 4)) {
		int n = (h[4] << 8) | h[5];
		for (int i = 0; i < n; i++) {
			uint32 at = 6 + (uint32) i * N64W_ENTRY;
			uint8 e[4];
			SDL_RWseek(f, at, RW_SEEK_SET);
			if (SDL_RWread(f, e, 1, 4) != 4) break;
			n64_prebuilt_walls[((uint32) e[0] << 16) | ((e[2] << 8) | e[3])] = at;
		}
	}
	SDL_RWclose(f);
}

void n64_rdp_set_stream(const bitmap_definition *b, short collection, short bitmap);	// Rasterizer_N64.cpp
const uint8 *n64_collection_remap(short collection) { return n64_remap[collection]; }
static SDL_RWops *n64b_walls, *n64b_rgba, *n64b_full;
static uint8 *n64_build_scratch;	// working space while a level's textures are made (n64_rdp_build_end gives it back)
static void n64_rdp_build_begin()
{
	extern void n64_rdp_tex_index_ready();	// Rasterizer_N64.cpp
	n64_rdp_tex_index_ready();
	n64_load_prebuilt_index();
	n64b_walls = n64_prebuilt_walls.empty() ? NULL : SDL_RWFromFile("rom:/Walls.n64w", "rb");
	n64b_rgba = n64_rgba_walls.empty() ? NULL : SDL_RWFromFile("rom:/Walls.rgb", "rb");
	n64b_full = n64_full_walls.empty() ? NULL : SDL_RWFromFile("rom:/Walls.ci8", "rb");
	// control panels (switches, terminals, rechargers) get sharper textures
	n64_panel_shapes.clear();
	n64_for_each_panel_shape(n64_mark_panel);
}
static void n64_rdp_build_end()
{
	free(n64_build_scratch); n64_build_scratch = nullptr;
	extern void n64_rdp_wall_scratch_free();	// Rasterizer_N64.cpp
	n64_rdp_wall_scratch_free();
	if (n64b_walls) SDL_RWclose(n64b_walls);
	if (n64b_rgba) SDL_RWclose(n64b_rgba);
	if (n64b_full) SDL_RWclose(n64b_full);
	n64b_walls = n64b_rgba = n64b_full = NULL;
}
// With 8 MB the skies are shown in full colour: rom:/Skies.n64
// (tools/prehalve_shapes.py) has pixels of the same size as the 8-bit ones,
// with their own colours, read over them. old: the 8-bit ones read back from
// the shapes file (draw test OLD SKY). 4 MB: as loaded, never read
uint8 *n64_rdp_sky_begin(const bitmap_definition *b, int *bytes);	// Rasterizer_N64.cpp
void n64_rdp_sky_end(const bitmap_definition *b, const uint16_t *own);
extern "C" { int n64_old_sky; }
#define N6SK_ENTRY (16 + 512 + 270 * 512)
static void n64_sky_read(short c, short bi, const bitmap_definition *b, bool old)
{
	if (n64_low_ram) return;
	SDL_RWops *f = SDL_RWFromFile("rom:/Skies.n64", "rb");
	if (!f) return;	// (Marathon 1 has none)
	uint8 h[16], e[16];
	uint32 at = 0;
	if (SDL_RWread(f, h, 1, 16) == 16 && !memcmp(h, "N6SK", 4)) {
		const int n = (h[4] << 8) | h[5];
		for (int i = 0; i < n && !at; i++) {
			SDL_RWseek(f, 16 + i * N6SK_ENTRY, RW_SEEK_SET);
			if (SDL_RWread(f, e, 1, 16) != 16) break;
			if (e[0] == c && ((e[2] << 8) | e[3]) == bi) at = 16 + i * N6SK_ENTRY;
		}
	}
	int bytes = 0;
	uint8 *px = at ? n64_rdp_sky_begin(b, &bytes) : nullptr;
	const uint32 offset = at ? ((uint32) e[4] << 24) | (e[5] << 16) | (e[6] << 8) | e[7] : 0;
	const uint32 size = at ? ((uint32) e[8] << 24) | (e[9] << 16) | (e[10] << 8) | e[11] : 0;
	if (px && size == (uint32) bytes) {
		static uint16_t own[256];
		auto full = [&]() {
			SDL_RWseek(f, at + 16, RW_SEEK_SET);
			return SDL_RWread(f, own, 1, 512) == 512 && SDL_RWread(f, px, 1, bytes) == (size_t) bytes;
		};
		auto eight = [&]() {	// remapped to the level's palette, as when loaded
			SDL_RWops *s = ShapesFile.GetRWops();
			ShapesFile.SetPosition(0);
			SDL_RWseek(s, SDL_RWtell(s) + offset, RW_SEEK_SET);
			const size_t got = SDL_RWread(s, px, 1, bytes);
			for (size_t i = 0; i < got; i++) px[i] = n64_remap[c][px[i]];
			return got == (size_t) bytes;
		};
		bool as_old = old;
		if (old ? !eight() : !full()) {	// a short read: the other one, not a picture half of each
			as_old = !old;
			if (as_old) eight(); else full();
		}
		n64_rdp_sky_end(b, as_old ? nullptr : own);
	}
	else if (px) n64_rdp_sky_end(b, nullptr);	// (not this sky's size: left as it was)
	SDL_RWclose(f);
}
// the draw test's switch, between frames: the loaded skies read again
extern "C" void n64_sky_swap(int old)
{
	if (n64_low_ram) return;
	n64_old_sky = old;
	for (short c = _collection_landscape1; c <= _collection_landscape4; c++) {
		collection_definition *cd = get_collection_definition(c);
		if (!cd) continue;
		for (size_t bi = 0; bi < cd->bitmaps.size(); ++bi)
			if (!cd->bitmaps[bi].empty())
				n64_sky_read(c, (short) bi, (const bitmap_definition *) &cd->bitmaps[bi][0], old != 0);
	}
}
// one collection's RDP textures; its pixels are then let go (stubs kept)
static void n64_rdp_build_collection(short c)
{
	SDL_RWops *walls = n64b_walls, *rgba = n64b_rgba, *full = n64b_full;
	{
		collection_definition *cd = get_collection_definition(c);
		if (!cd || cd->type == _interface_collection) return;
		std::vector<bool> hires(cd->bitmaps.size(), false), panel(cd->bitmaps.size(), false), panel64(cd->bitmaps.size(), false);
		for (auto &ps : n64_panel_shapes)
			if (ps.first == c && ps.second >= 0 && ps.second < (short) cd->low_level_shapes.size()) {
				short bi = cd->low_level_shapes[ps.second].bitmap_index;
				if (bi >= 0 && bi < (short) hires.size()) {
					hires[bi] = panel[bi] = !n64_low_ram;	// (4 MB: no full-colour or full-size ones)
					panel64[bi] = true;	// (4 MB: 64x64, 16 colours: the other walls are 32x32)
				}
			}
		// glowing textures (screens, signs, lights) too: colours the shading
		// tables keep as bright in the darkest table as in the brightest
		const uint8 *dark = (const uint8 *) get_collection_shading_tables(c, 0);
		const uint8 *bright = dark && number_of_shading_tables > 1 ? dark + MAXIMUM_SHADING_TABLE_INDEXES * (number_of_shading_tables - 1) : nullptr;
		// full-size panels' colours: the collection's own, alpha = glowing
		static uint16_t tlut[256];
		bool have_tlut = false;
		for (size_t bi = 0; bi < cd->bitmaps.size(); ++bi) {
			auto &v = cd->bitmaps[bi];
			if (v.empty()) continue;
			bitmap_definition *b = (bitmap_definition *) &v[0];
			bool built = false;
			// glowing texels (colours as bright in the darkest shading table
			// as in the brightest; Marathon 2's wall palettes don't flag them)
			if (!n64_build_scratch) n64_build_scratch = (uint8 *) malloc(64 * 64 + 136 * 65);	// (gmask, rgb_data: were 13 KB of statics)
			static uint8 n64_gmask_none[1];
			uint8 *gmask = n64_build_scratch ? n64_build_scratch : n64_gmask_none;
			bool have_mask = false;
			if (bright && b->bytes_per_row != NONE && b->width == b->height && b->bit_depth == 8 && !(b->flags & N64_NOPIX_BIT)) {
				const int rows = (b->flags & _COLUMN_ORDER_BIT) ? b->width : b->height;
				const uint8 *px = (const uint8 *) b + sizeof(bitmap_definition) + rows * sizeof(pixel8 *);
				const int n = b->width * b->height;
				const bool keep = b->width == 64 && n64_build_scratch;	// (no working space: no glow mask)
				int glow = 0;
				for (int i = 0; i < n; i++) {
					uint8 q = px[i];
					bool g = q && dark[q] == bright[q] && dark[q];
					if (g) {
						const rgb_color &col = n64_level_palette.colors[bright[q]];   // skip black: it "glows" too
						g = (col.red >> 8) + (col.green >> 8) + (col.blue >> 8) >= 90;
					}
					if (keep) gmask[i] = g;
					glow += g;
				}
				have_mask = keep;
				if (glow * 50 >= n) hires[bi] = true;   // at least 2% glowing: 64x64
			}
			// control panels: their original 128x128, 8-bit (drawn in 16 pieces)
			if (full && panel[bi] && bright) {
				auto pf = n64_full_walls.find(((uint32) c << 16) | (uint32) bi);
				if (pf != n64_full_walls.end()) {
					if (!have_tlut) {
						for (int k = 0; k < 256; k++) {
							uint16_t v = 0;
							if (k < cd->color_count && (size_t) k < cd->color_tables.size()) {
								const rgb_color_value &col = cd->color_tables[k];
								const uint8 q = n64_remap[c][k];
								bool g = q && dark[q] == bright[q] && dark[q];
								if (g) {
									const rgb_color &lc = n64_level_palette.colors[bright[q]];   // skip black: it "glows" too
									g = (lc.red >> 8) + (lc.green >> 8) + (lc.blue >> 8) >= 90;
								}
								v = (uint16_t) (((col.red >> 11) << 11) | ((col.green >> 11) << 6) | ((col.blue >> 11) << 1) | (g ? 1 : 0));
							}
							tlut[k] = v;
						}
						have_tlut = true;
					}
					uint8 *buf = (uint8 *) malloc(N6C8_SIZE);
					if (buf) {
						SDL_RWseek(full, pf->second, RW_SEEK_SET);
						if (SDL_RWread(full, buf, 1, N6C8_SIZE) == N6C8_SIZE)
							built = n64_rdp_set_full_wall(b, buf, tlut);
						free(buf);
					}
				}
			}
			// control panels (if not at full size): full colour, 64x64 (drawn in quarters).
			// Glowing textures stay 64x64 16-colour (below): they're common, and
			// full colour costs 4 pieces x 2 passes each
			if (rgba && panel[bi] && !built) {
				auto pr = n64_rgba_walls.find(((uint32) c << 16) | (uint32) bi);
				if (pr != n64_rgba_walls.end()) {
					uint8 *rgb_data = n64_build_scratch ? n64_build_scratch + 64 * 64 : nullptr;
					SDL_RWseek(rgba, pr->second, RW_SEEK_SET);
					if (rgb_data && SDL_RWread(rgba, rgb_data, 1, 136 * 65) == 136 * 65)
					{
						if (have_mask)	// glow bit (bit 0 of each RGBA5551 texel) from the runtime test
							for (int r = 0; r < 65; r++)
								for (int k = 0; k < 65; k++) {
									uint8 &lo = rgb_data[r * 136 + k * 2 + 1];
									lo = (lo & ~1) | gmask[(r & 63) * 64 + (k & 63)];
								}
						built = n64_rdp_set_rgba_wall(b, rgb_data);
					}
				}
			}
			auto pw = walls && !built ? n64_prebuilt_walls.find(((uint32) c << 16) | (uint32) bi) : n64_prebuilt_walls.end();
			if (pw != n64_prebuilt_walls.end()) {	// made at build time: read the size wanted
				static uint8 e[N64W_ENTRY];
				SDL_RWseek(walls, pw->second, RW_SEEK_SET);
				if (SDL_RWread(walls, e, 1, N64W_ENTRY) == N64W_ENTRY) {
					const bool hi = n64_low_ram ? (bool) panel64[bi] : (N64_WALLS_64 || hires[bi] || (e[4] & 4));	// (4 MB: 32x32 but control panels)
					uint8 idx[16];
					const uint8 *src_idx = e + 6 + (hi ? 16 : 0);
					for (int k = 0; k < 16; k++) idx[k] = n64_remap[c][src_idx[k]];
					const bool alpha = (e[4] & (hi ? 2 : 1)) != 0;
					if (alpha) idx[0] = 0;
					built = n64_rdp_set_prebuilt_wall(b, hi ? 64 : 32, alpha, idx, e + 6 + 32 + (hi ? 512 : 0));
				}
			}
			if (!built && (b->flags & N64_NOPIX_BIT) && b->bytes_per_row == NONE) {	// 4 MB: streamed (no pixels here)
				extern bool n64_rdp_set_streamed_sprite(const bitmap_definition *b, short collection, short bitmap);
				built = n64_rdp_set_streamed_sprite(b, c, (short) bi);
			}
			{	// Survival: its aliens' sprites kept at quarter size (Rasterizer_N64.cpp's n64_sprite_quarter)
				extern bool n64_sprite_quarter;
				extern bool n64_survival_active;
				// (4 MB, n64_low_ram: every sprite, the weapons in hand too)
				n64_sprite_quarter = b->bytes_per_row == NONE &&
					((n64_survival_active && (c == 2 || c == 5 || (c >= 8 && c <= 12) || (c >= 14 && c <= 16) || c == 31)) ||
					 (n64_low_ram && c != _collection_interface));
			}
			extern int n64_sprite_shrink_shift;	// Rasterizer_N64.cpp
			n64_sprite_shrink_shift = (n64_low_ram && c == _collection_items) ? 2 : 1;	// 4 MB: pickups a quarter of full size too
			const bool n64_ok = built || (!(b->flags & N64_NOPIX_BIT) && n64_rdp_build_texture(b, &n64_level_palette, N64_WALLS_64 || hires[bi]));
			n64_sprite_shrink_shift = 1;
			{ extern bool n64_sprite_quarter; n64_sprite_quarter = false; }
			if (!n64_ok) continue;
			if (c >= _collection_landscape1 && c <= _collection_landscape4 && !n64_old_sky)
				n64_sky_read(c, (short) bi, b, false);	// 8 MB: in full colour
			if (!built && b->bytes_per_row == NONE && c != _collection_items && c != _collection_player)
				n64_rdp_set_stream(b, c, (short) bi);	// a halved sprite: its full-size copy is streamed (Rasterizer_N64.cpp)
			extern bool n64_rdp_texture_borrows(const bitmap_definition *b);
			if (n64_rdp_texture_borrows(b)) continue;	// a full-size sky: drawn from these pixels
			int rows = (b->flags & _COLUMN_ORDER_BIT) ? b->width : b->height;
			size_t head = sizeof(bitmap_definition) + rows * sizeof(pixel8 *);
			// 4 MB: the size alone (the renderer draws from the texture, keyed
			// by this record; nothing reads a level picture's rows on the N64),
			// without the table of row positions: a few hundred bytes each,
			// a few hundred KB a level
			const bool n64_slim = n64_low_ram != 0;
			if (n64_slim && v.size() == sizeof(bitmap_definition))
			{	// (n64_load_bitmap_header's is that small already: kept, not copied)
				b->flags &= ~N64_NOPIX_BIT;
				b->row_addresses[0] = nullptr;
				continue;
			}
			std::vector<uint8> stub(n64_slim ? sizeof(bitmap_definition) : head + (b->bytes_per_row == NONE ? rows * 4 : 0), 0);
			memcpy(&stub[0], &v[0], sizeof(bitmap_definition));
			bitmap_definition *sb = (bitmap_definition *) &stub[0];
			sb->flags &= ~N64_NOPIX_BIT;
			n64_rdp_rekey(b, sb);
			sb->row_addresses[0] = n64_slim ? nullptr : calculate_bitmap_origin(sb);
			if (!n64_slim) precalculate_bitmap_row_addresses(sb);
			v.swap(stub);
		}
	}
}
static void n64_rdp_build_collections()
{
	n64_rdp_build_begin();
	for (short c = 0; c < MAXIMUM_COLLECTIONS; ++c) n64_rdp_build_collection(c);
	n64_rdp_build_end();
}
#endif

#ifdef A1_N64
// 4 MB: every set unloaded and every texture gone: the level area starts over
// (load_collections; game_wad.cpp's goto_level, before the next map is read)
// 4 MB, the game over: every set but the interface unloaded
void n64_unload_level_collections()
{
	for (short c = 0; c < MAXIMUM_COLLECTIONS; c++)
		if (c != _collection_interface && collection_loaded(&collection_headers[c])) unload_collection(&collection_headers[c]);
}
void n64_level_area_release()
{
	if (!n64_low_ram) return;
	for (short c = 0; c < MAXIMUM_COLLECTIONS; c++)
		if (c != _collection_interface && collection_loaded(&collection_headers[c])) return;	// (something still in it: not yet)
	std::vector<short>().swap(n64_collect_shapes);
	std::vector<uint8>().swap(n64_bitmap_scratch);
	n64_level_arena_reset();
}
int n64_loading_collection = -1;	// shown on the crash screen (crash_n64.cpp)
unsigned n64_gfx_ms[3];	// load timing: reading collections, colours/shading tables, RDP textures
#endif
void load_collections(
	bool with_progress_bar,
	bool is_opengl)
{
#ifdef A1_N64
	const uint64_t n64_t_read = machine_tick_count();
#endif
	struct collection_header *header;
	short collection_index;

	if (with_progress_bar)
	{
//		open_progress_dialog(_loading_collections);
//		draw_progress_bar(0, 2*MAXIMUM_COLLECTIONS);
	}
	precalculate_bit_depth_constants();
#if defined(A1_N64) && defined(N64_RDP)
	n64_rdp_textures_clear();	// every collection is reloaded below
#endif
		
	/* first go through our list of shape collections and dispose of any collections which
		were marked for unloading.  at the same time, unlock all those collections which
		will be staying (so the heap can move around) */
	for (collection_index= 0, header= collection_headers; collection_index<MAXIMUM_COLLECTIONS; ++collection_index, ++header)
	{
//		if (with_progress_bar)
//			draw_progress_bar(collection_index, 2*MAXIMUM_COLLECTIONS);
		if (true)
		{
			if (collection_loaded(header))
			{
				unload_collection(header);
			}
			OGL_UnloadModelsImages(collection_index);
			SW_Texture_Extras::instance()->Unload(collection_index);
		}
	}
	
#if defined(A1_N64) && defined(N64_RDP)
	if (n64_low_ram) { color_environment_begin(); n64_rdp_build_begin(); }
#endif
#ifdef A1_N64
	if (n64_low_ram) {	// every set is unloaded and every texture gone: the level area starts over
		n64_level_area_release();
		malloc_trim(0);	// (as goto_level: else co-op's 160 KB sprite cache was refused, two level changes in three)
		// the sprites of the sets about to load stream from the cartridge
		// (Rasterizer_N64.cpp): which they are, and the cache they go into
		bool loading[MAXIMUM_COLLECTIONS];
		for (int c = 0; c < MAXIMUM_COLLECTIONS; c++)
			loading[c] = (collection_headers[c].status & markLOAD) && c != _collection_interface &&
				true;	// (pickups, the weapons in hand and the players too: their copies)
		extern void n64_sprite_low_index(const bool *loading, int players);
		n64_sprite_low_index(loading, dynamic_world ? dynamic_world->player_count : 1);
#ifndef N64_GAME_M1
		n64_sky_room_free();
		for (int c = _collection_landscape1; c <= _collection_landscape4; c++) if (loading[c] && !n64_sky_room) n64_sky_room = malloc(34880);
#endif
	}
#endif
	/* ... then go back through the list of collections and load any that we were asked to */
	for (collection_index= 0, header= collection_headers; collection_index<MAXIMUM_COLLECTIONS; ++collection_index, ++header)
	{
//		if (with_progress_bar)
//			draw_progress_bar(MAXIMUM_COLLECTIONS+collection_index, 2*MAXIMUM_COLLECTIONS);
#ifdef A1_N64
		if (with_progress_bar)
			sdl_n64_loading(0, 100 + 700 * collection_index / MAXIMUM_COLLECTIONS);
#endif
		/* don’t reload collections which are already in memory, but do lock them */
		if (collection_loaded(header))
		{
			// In case the substitute images had been changed by some level-specific MML...
//			OGL_LoadModelsImages(collection_index);
			lock_collection(header);
		}
		else
		{
			if (header->status&markLOAD)
			{
				/* load and decompress collection */
#ifdef A1_N64
				n64_loading_collection = collection_index;
#endif
				bool n64_loaded;
				{
#ifdef A1_N64
					const int n64_was = n64_level_arena_set(n64_low_ram && collection_index != _collection_interface);	// (4 MB: the set's tables and records in the level area; the interface's stay out: it outlives a game)
					struct Restore { int w; ~Restore() { n64_level_arena_set(w); } } n64_restore = { n64_was };
#endif
					n64_loaded = load_collection(collection_index, (header->status&markSTRIP) ? true : false);
				}
				if (!n64_loaded)
				{
					if (shapes_file_version != M1_SHAPES_VERSION)
					{
						alert_out_of_memory();
					}
				}
//				OGL_LoadModelsImages(collection_index);
#if defined(A1_N64) && defined(N64_RDP)
				else if (n64_low_ram)
				{	// 4 MB: remapped and made into textures now, so only one
					// collection's full pixels are in memory at a time
					N64ArenaOn area;	// (its pictures' records and the texture index's entries too)
					color_environment_collection(collection_index, is_opengl);
					n64_rdp_build_collection(collection_index);
					// (its colours are in the textures now; up to 46 KB, which Infinity's biggest levels need, and Marathon 2's last one after another level)
					if (collection_index != _collection_interface) {
						collection_definition *cd = get_collection_definition(collection_index);
						if (cd) std::vector<rgb_color_value>().swap(cd->color_tables);
					}
				}
#endif
			}
		}
		
		/* clear action flags */
		header->status= markNONE;
		header->flags= 0;
	}

#ifdef A1_N64
	n64_loading_collection = -1;
	// the full-size scratch bitmap is only needed while loading
	std::vector<uint8>().swap(n64_bitmap_scratch);
#ifndef N64_GAME_M1
	n64_sky_room_free();	// (not used: a sky of another size)
#endif
#endif
#if defined(A1_N64) && defined(N64_RDP)
	if (n64_low_ram) {	// (each collection was done as it loaded)
		n64_rdp_build_end();
		color_environment_end();
		extern int n64_tex_failed;	// Rasterizer_N64.cpp
		if (n64_tex_failed) screen_printf("4 MB: %d textures didn't fit", n64_tex_failed);
		return;
	}
#endif
	Plugins::instance()->load_shapes_patches(is_opengl);

	if (shapes_patch.size())
	{
		SDL_RWops *f = SDL_RWFromMem(&shapes_patch[0], shapes_patch.size());
		load_shapes_patch(f, true);
		SDL_RWclose(f);
	}

	/* remap the shapes, recalculate row base addresses, build our new world color table and
		(finally) update the screen to reflect our changes */
#ifdef A1_N64
	const uint64_t n64_t_col = machine_tick_count();
	n64_gfx_ms[0] = (unsigned) (n64_t_col - n64_t_read);
#endif
	update_color_environment(is_opengl);
#ifdef A1_N64
	const uint64_t n64_t_tex = machine_tick_count();
	n64_gfx_ms[1] = (unsigned) (n64_t_tex - n64_t_col);
#endif
#if defined(A1_N64) && defined(N64_RDP)
	n64_rdp_build_collections();	// after the remap: pixels are now shared-palette colours
#ifdef A1_N64
	n64_gfx_ms[2] = (unsigned) (machine_tick_count() - n64_t_tex);
#endif
#endif

	// load software enhancements
	if (!is_opengl) {
		for (collection_index= 0, header= collection_headers; collection_index < MAXIMUM_COLLECTIONS; ++collection_index, ++header)
		{
			if (collection_loaded(header))
			{
				SW_Texture_Extras::instance()->Load(collection_index);
			}
		}
	}
//	if (with_progress_bar)
//		close_progress_dialog();
}

#ifdef HAVE_OPENGL

int count_replacement_collections()
{
	int total_replacements = 0;
	short collection_index;
	struct collection_header *header;
	for (collection_index = 0, header = collection_headers; collection_index < MAXIMUM_COLLECTIONS; ++collection_index, ++header)
	{
		if (collection_loaded(header))
		{
			total_replacements += OGL_CountModelsImages(collection_index);
		}
	}

	return total_replacements;
}

void load_replacement_collections()
{
	struct collection_header *header;
	short collection_index;

	for (collection_index= 0, header= collection_headers; collection_index < MAXIMUM_COLLECTIONS; ++collection_index, ++header)
	{
		if (collection_loaded(header))
		{
			OGL_LoadModelsImages(collection_index);
		}
	}
}

#endif
		
/* ---------- private code */

static void precalculate_bit_depth_constants(
	void)
{
	switch (bit_depth)
	{
		case 8:
			number_of_shading_tables= 32;
			shading_table_fractional_bits= 5;
#if defined(A1_N64) && defined(N64_RDP)
			// 4 MB: the RDP renderer reads only the darkest and the brightest
			// table (Rasterizer_N64.cpp: bright_table, draw_glow; the light
			// level is the RDP's colour), so only those two are made: 16x
			// less memory (~200 KB a level)
			if (n64_low_ram) { number_of_shading_tables= 2; shading_table_fractional_bits= 1; }
#endif
//			next_shading_table_shift= 8;
			shading_table_size= PIXEL8_MAXIMUM_COLORS*sizeof(pixel8);
			break;
		case 16:
			number_of_shading_tables= 64;
			shading_table_fractional_bits= 6;
//			next_shading_table_shift= 9;
			shading_table_size= PIXEL8_MAXIMUM_COLORS*sizeof(pixel16);
			break;
		case 32:
			number_of_shading_tables= 256;
			shading_table_fractional_bits= 8;
//			next_shading_table_shift= 10;
			shading_table_size= PIXEL8_MAXIMUM_COLORS*sizeof(pixel32);
			break;
	}
}

/* given a list of RGBColors, find out which one, if any, match the given color.  if there
	aren’t any matches, add a new entry and return that index. */
static short find_or_add_color(
	struct rgb_color_value *color,
	struct rgb_color_value *colors,
	short *color_count, 
	bool update_flags = true)
{
	short i;
	
	// LP addition: save initial color-table pointer, just in case we overflow
	struct rgb_color_value *colors_saved = colors;
	
	// = 1 to skip the transparent color
	for (i= 1, colors+= 1; i<*color_count; ++i, ++colors)
	{
		if (colors->red==color->red && colors->green==color->green && colors->blue==color->blue)
		{
			if (update_flags) colors->flags= color->flags;
			return i;
		}
	}
	
	// LP change: added a fallback strategy; if there were too many colors,
	// then find the closest one
	if (*color_count >= PIXEL8_MAXIMUM_COLORS)
	{
		// Set up minimum distance, its index
		// Strictly speaking, the distance squared, since that will be
		// what we will be calculating.
		// The color values are data type "word", which is unsigned short;
		// this explains the initial choice of minimum value --
		// as greater than any possible such value.
		double MinDiffSq = 3*double(65536)*double(65536);
		short MinIndx = 0;
		
		// Rescan
		colors = colors_saved;
		for (i= 1, colors+= 1; i<*color_count; ++i, ++colors)
		{
			double RedDiff = double(color->red) - double(colors->red);
			double GreenDiff = double(color->green) - double(colors->green);
			double BlueDiff = double(color->blue) - double(colors->blue);
			double DiffSq = RedDiff*RedDiff + GreenDiff*GreenDiff + BlueDiff*BlueDiff;
			if (DiffSq < MinDiffSq)
			{
				MinIndx = i;
				MinDiffSq = DiffSq;
			}
		}
		return MinIndx;
	}
	
	// assert(*color_count<PIXEL8_MAXIMUM_COLORS);
	*colors= *color;
	
	return (*color_count)++;
}

// (split into steps so that, on 4 MB, each collection can be remapped and
// made into RDP textures as soon as it's read: load_collections)
static pixel8 ce_remapping_table[PIXEL8_MAXIMUM_COLORS];
static struct rgb_color_value ce_colors[PIXEL8_MAXIMUM_COLORS];
static short ce_color_count;
static void color_environment_begin()
{
	memset(ce_remapping_table, 0, PIXEL8_MAXIMUM_COLORS*sizeof(pixel8));

	// dummy color to hold the first index (zero) for transparent pixels
	ce_colors[0].red= ce_colors[0].green= ce_colors[0].blue= 65535;
	ce_colors[0].flags= ce_colors[0].value= 0;
	ce_color_count= 1;
}
static void color_environment_end();
static void color_environment_collection(short collection_index, bool is_opengl);
static void update_color_environment(
	bool is_opengl)
{
	color_environment_begin();
	/* loop through all collections, only paying attention to the loaded ones.  we’re
		depending on finding the gray run (white to black) first; so it’s the responsibility
		of the lowest numbered loaded collection to give us this */
	for (short collection_index=0;collection_index<MAXIMUM_COLLECTIONS;++collection_index)
		color_environment_collection(collection_index, is_opengl);
	color_environment_end();
}
static void color_environment_collection(short collection_index, bool is_opengl)
{
	pixel8 *remapping_table = ce_remapping_table;
	struct rgb_color_value *colors = ce_colors;
	short &color_count = ce_color_count;
	short bitmap_index;
	{
		struct collection_definition *collection= get_collection_definition(collection_index);

//		dprintf("collection #%d", collection_index);
		
		if (collection && collection->bitmap_count)
		{
			struct rgb_color_value *primary_colors= get_collection_colors(collection_index, 0)+NUMBER_OF_PRIVATE_COLORS;
			assert(primary_colors);
			short color_index, clut_index;

//			if (collection_index==15) dprintf("primary clut %p", primary_colors);
//			dprintf("primary clut %d entries;dm #%d #%d", collection->color_count, primary_colors, collection->color_count*sizeof(ColorSpec));

			/* add the colors from this collection’s primary color table to the aggregate color
				table and build the remapping table */
			for (color_index=0;color_index<collection->color_count-NUMBER_OF_PRIVATE_COLORS;++color_index)
			{
				primary_colors[color_index].value= remapping_table[primary_colors[color_index].value]= 
					find_or_add_color(&primary_colors[color_index], colors, &color_count);
			}
			
#if defined(A1_N64) && defined(N64_RDP)
			memcpy(n64_remap[collection_index], remapping_table, 256);	// for prebuilt wall textures
#endif
			/* then remap the collection and recalculate the base addresses of each bitmap */
			for (bitmap_index= 0; bitmap_index<collection->bitmap_count; ++bitmap_index)
			{
				struct bitmap_definition *bitmap= get_bitmap_definition(collection_index, bitmap_index);
				assert(bitmap);
				
				/* calculate row base addresses ... */
				bitmap->row_addresses[0]= calculate_bitmap_origin(bitmap);
#if defined(A1_N64) && defined(N64_RDP)
				if (!(bitmap->flags & N64_NOPIX_BIT))	// (no row table room needed beyond the first)
#endif
				precalculate_bitmap_row_addresses(bitmap);

				/* ... and remap it */
#if defined(A1_N64) && defined(N64_RDP)
				if (!(bitmap->flags & N64_NOPIX_BIT))	// (4 MB: walls read without pixels)
#endif
				remap_bitmap(bitmap, remapping_table);
			}
			
			/* build a shading table for each clut in this collection */
			for (clut_index= 0; clut_index<collection->clut_count; ++clut_index)
			{
				void *primary_shading_table= get_collection_shading_tables(collection_index, 0);
				short collection_bit_depth= collection->type==_interface_collection ? 8 : bit_depth;

				if (clut_index)
				{
					struct rgb_color_value *alternate_colors= get_collection_colors(collection_index, clut_index)+NUMBER_OF_PRIVATE_COLORS;
					assert(alternate_colors);
					void *alternate_shading_table= get_collection_shading_tables(collection_index, clut_index);
					pixel8 shading_remapping_table[PIXEL8_MAXIMUM_COLORS];
					
					memset(shading_remapping_table, 0, PIXEL8_MAXIMUM_COLORS*sizeof(pixel8));
					
//					dprintf("alternate clut %d entries;dm #%d #%d", collection->color_count, alternate_colors, collection->color_count*sizeof(ColorSpec));
					
					/* build a remapping table for the primary shading table which we can use to
						calculate this alternate shading table */
					for (color_index= 0; color_index<PIXEL8_MAXIMUM_COLORS; ++color_index) shading_remapping_table[color_index]= static_cast<pixel8>(color_index);
					for (color_index= 0; color_index<collection->color_count-NUMBER_OF_PRIVATE_COLORS; ++color_index)
					{
						shading_remapping_table[find_or_add_color(&primary_colors[color_index], colors, &color_count, false)]= 
							find_or_add_color(&alternate_colors[color_index], colors, &color_count);
					}
//					shading_remapping_table[iBLACK]= iBLACK; /* make iBLACK==>iBLACK remapping explicit */

					switch (collection_bit_depth)
					{
						case 8:
							/* duplicate the primary shading table and remap it */
							memcpy(alternate_shading_table, primary_shading_table, get_shading_table_size(collection_index));
							map_bytes((unsigned char *)alternate_shading_table, shading_remapping_table, get_shading_table_size(collection_index));
							break;
						
						case 16:
							build_shading_tables16(colors, color_count, (pixel16 *)alternate_shading_table, shading_remapping_table, is_opengl); break;
							break;
						
						case 32:
							build_shading_tables32(colors, color_count, (pixel32 *)alternate_shading_table, shading_remapping_table, is_opengl); break;
							break;
						
						default:
							assert(false);
							break;
					}
				}
				else
				{
					/* build the primary shading table */
					switch (collection_bit_depth)
					{
					case 8: build_shading_tables8(colors, color_count, (unsigned char *)primary_shading_table); break;
					case 16: build_shading_tables16(colors, color_count, (pixel16 *)primary_shading_table, (byte *) NULL, is_opengl); break;
					case 32: build_shading_tables32(colors, color_count,  (pixel32 *)primary_shading_table, (byte *) NULL, is_opengl); break;
						default:
							assert(false);
							break;
					}
				}
			}
			
			build_collection_tinting_table(colors, color_count, collection_index, is_opengl);
			
			/* 8-bit interface, non-8-bit main window; remember interface CLUT separately */
			if (collection_index==_collection_interface && interface_bit_depth==8 && bit_depth!=interface_bit_depth) _change_clut(change_interface_clut, colors, color_count);
			
			/* if we’re not in 8-bit, we don’t have to carry our colors over into the next collection */
			if (bit_depth!=8) color_count= 1;
		}
	}
#if defined(A1_N64) && defined(N64_RDP)
	// the palette so far (for textures built straight after this collection;
	// colours already added keep their places)
	n64_level_palette.color_count = color_count;
	for (short i = 0; i < PIXEL8_MAXIMUM_COLORS; ++i) {
		n64_level_palette.colors[i].red = i < color_count ? colors[i].red : 0;
		n64_level_palette.colors[i].green = i < color_count ? colors[i].green : 0;
		n64_level_palette.colors[i].blue = i < color_count ? colors[i].blue : 0;
	}
#endif
}
static void color_environment_end()
{
	struct rgb_color_value *colors = ce_colors;
	short color_count = ce_color_count;

	/* change the screen clut and rebuild our shading tables */
#if defined(A1_N64) && defined(N64_RDP)
	// keep this level's palette for the RDP textures built right after this
	// (world_color_table isn't updated to it until later)
	n64_level_palette.color_count = color_count;
	for (short i = 0; i < PIXEL8_MAXIMUM_COLORS; ++i) {
		n64_level_palette.colors[i].red = i < color_count ? colors[i].red : 0;
		n64_level_palette.colors[i].green = i < color_count ? colors[i].green : 0;
		n64_level_palette.colors[i].blue = i < color_count ? colors[i].blue : 0;
	}
#endif
	_change_clut(change_screen_clut, colors, color_count);
}

static void _change_clut(
	void (*change_clut_proc)(struct color_table *color_table),
	struct rgb_color_value *colors,
	short color_count)
{
	struct color_table color_table;
	struct rgb_color *color;
	short i;
	
	color= color_table.colors;
	color_table.color_count= PIXEL8_MAXIMUM_COLORS;
	for (i= 0; i<color_count; ++i, ++color, ++colors)
	{
		*color= *((struct rgb_color *)&colors->red);
	}
	for (i= color_count; i<PIXEL8_MAXIMUM_COLORS; ++i, ++color)
	{
		color->red= color->green= color->blue= 0;
	}
	change_clut_proc(&color_table);
}

#ifndef SCREAMING_METAL
static void build_shading_tables8(
	struct rgb_color_value *colors,
	short color_count,
	pixel8 *shading_tables)
{
	short i;
	short start, count, level, value;
	
	objlist_set(shading_tables, iBLACK, PIXEL8_MAXIMUM_COLORS);
	
	start= 0, count= 0;
	while (get_next_color_run(colors, color_count, &start, &count))
	{
		for (i= 0; i<count; ++i)
		{
			assert(number_of_shading_tables > 1);
			short adjust= start ? 1 : 0;

			for (level= 0; level<number_of_shading_tables; ++level)
			{
				struct rgb_color_value *color= colors + start + i;
				short multiplier= (color->flags&SELF_LUMINESCENT_COLOR_FLAG) ? (level>>1) : level;

				value= i + (multiplier*(count+adjust-i))/(number_of_shading_tables-1);
				if (value>=count) value= iBLACK; else value= start+value;
				shading_tables[PIXEL8_MAXIMUM_COLORS*(number_of_shading_tables-level-1)+start+i]= value;
			}
		}
	}
}
#else
short find_closest_color(
	struct rgb_color_value *color,
	struct rgb_color_value *colors,
	short color_count)
{
	short i;
	int32 closest_delta= INT32_MAX;
	short closest_index= 0;
	
	// = 1 to skip the transparent color
	for (i= 1, colors+= 1; i<color_count; ++i, ++colors)
	{
		int32 delta= (int32)ABS(colors->red-color->red) +
			(int32)ABS(colors->green-color->green) +
			(int32)ABS(colors->blue-color->blue);
		
		if (delta<closest_delta) closest_index= i, closest_delta= delta;
	}

	return closest_index;
}

static void build_shading_tables8(
	struct rgb_color_value *colors,
	short color_count,
	pixel8 *shading_tables)
{
	short i;
	short start, count, level;
	
	objlist_set(shading_tables, iBLACK, PIXEL8_MAXIMUM_COLORS);
	
	start= 0, count= 0;
	while (get_next_color_run(colors, color_count, &start, &count))
	{
		for (i= 0; i<count; ++i)
		{
			for (level= 0; level<number_of_shading_tables; ++level)
			{
				struct rgb_color_value *color= colors + start + i;
				rgb_color_value result;
				
				result.red= (color->red*level)/(number_of_shading_tables-1);
				result.green= (color->green*level)/(number_of_shading_tables-1);
				result.blue= (color->blue*level)/(number_of_shading_tables-1);
				shading_tables[PIXEL8_MAXIMUM_COLORS*level+start+i]=
					find_closest_color(&result, colors, color_count);
			}
		}
	}
}
#endif

static void build_shading_tables16(
	struct rgb_color_value *colors,
	short color_count,
	pixel16 *shading_tables,
	byte *remapping_table,
	bool is_opengl)
{
	short i;
	short start, count, level;
	
	objlist_set(shading_tables, 0, PIXEL8_MAXIMUM_COLORS);

	SDL_PixelFormat *fmt = &pixel_format_16;
	
	start= 0, count= 0;
	while (get_next_color_run(colors, color_count, &start, &count))
	{
		for (i=0;i<count;++i)
		{
			assert(number_of_shading_tables > 1);
			for (level= 0; level<number_of_shading_tables; ++level)
			{
				struct rgb_color_value *color= colors + (remapping_table ? remapping_table[start+i] : (start+i));
				short multiplier= (color->flags&SELF_LUMINESCENT_COLOR_FLAG) ? ((number_of_shading_tables>>1)+(level>>1)) : level;
				if (!is_opengl)
					// Find optimal pixel value for video display
					shading_tables[PIXEL8_MAXIMUM_COLORS*level+start+i]= 
						SDL_MapRGB(fmt,
						           ((color->red * multiplier) / (number_of_shading_tables-1)) >> 8,
						           ((color->green * multiplier) / (number_of_shading_tables-1)) >> 8,
						           ((color->blue * multiplier) / (number_of_shading_tables-1)) >> 8);
				else
				// Mac xRGB 1555 pixel format
				shading_tables[PIXEL8_MAXIMUM_COLORS*level+start+i]= 
					RGBCOLOR_TO_PIXEL16((color->red*multiplier)/(number_of_shading_tables-1),
						(color->green*multiplier)/(number_of_shading_tables-1),
						(color->blue*multiplier)/(number_of_shading_tables-1));
			}
		}
	}
}

static void build_shading_tables32(
	struct rgb_color_value *colors,
	short color_count,
	pixel32 *shading_tables,
	byte *remapping_table, 
	bool is_opengl)
{
	short i;
	short start, count, level;
	
	objlist_set(shading_tables, 0, PIXEL8_MAXIMUM_COLORS);
	
	SDL_PixelFormat *fmt = &pixel_format_32;

	start= 0, count= 0;
	while (get_next_color_run(colors, color_count, &start, &count))
	{
		for (i= 0; i<count; ++i)
		{
			assert(number_of_shading_tables > 1);
			for (level= 0; level<number_of_shading_tables; ++level)
			{
				struct rgb_color_value *color= colors + (remapping_table ? remapping_table[start+i] : (start+i));
				short multiplier= (color->flags&SELF_LUMINESCENT_COLOR_FLAG) ? ((number_of_shading_tables>>1)+(level>>1)) : level;
				
				if (!is_opengl)
					// Find optimal pixel value for video display
					shading_tables[PIXEL8_MAXIMUM_COLORS*level+start+i]= 
						SDL_MapRGB(fmt,
						           ((color->red * multiplier) / (number_of_shading_tables-1)) >> 8,
						           ((color->green * multiplier) / (number_of_shading_tables-1)) >> 8,
						           ((color->blue * multiplier) / (number_of_shading_tables-1)) >> 8);
				else
				// Mac xRGB 8888 pixel format
				shading_tables[PIXEL8_MAXIMUM_COLORS*level+start+i]= 
					RGBCOLOR_TO_PIXEL32((color->red*multiplier)/(number_of_shading_tables-1),
						(color->green*multiplier)/(number_of_shading_tables-1),
						(color->blue*multiplier)/(number_of_shading_tables-1));
			}
		}
	}
}

static void build_global_shading_table16(
	void)
{
	if (!global_shading_table16)
	{
		short value, shading_table;
		pixel16 *write;

		SDL_PixelFormat *fmt = &pixel_format_16;
		
		global_shading_table16= (pixel16 *) malloc(sizeof(pixel16)*number_of_shading_tables*NUMBER_OF_COLOR_COMPONENTS*(PIXEL16_MAXIMUM_COMPONENT+1));
		assert(global_shading_table16);
		
		write= global_shading_table16;
		for (shading_table= 0; shading_table<number_of_shading_tables; ++shading_table)
		{
			// Under SDL, the components may have different widths and different shifts
			int shift = fmt->Rshift + (3 - fmt->Rloss);
			for (value=0;value<=PIXEL16_MAXIMUM_COMPONENT;++value)
				*write++ = ((value*(shading_table))/(number_of_shading_tables-1))<<shift;
			shift = fmt->Gshift + (3 - fmt->Gloss);
			for (value=0;value<=PIXEL16_MAXIMUM_COMPONENT;++value)
				*write++ = ((value*(shading_table))/(number_of_shading_tables-1))<<shift;
			shift = fmt->Bshift + (3 - fmt->Bloss);
			for (value=0;value<=PIXEL16_MAXIMUM_COMPONENT;++value)
				*write++ = ((value*(shading_table))/(number_of_shading_tables-1))<<shift;
		}
	}
}

static void build_global_shading_table32(
	void)
{
	if (!global_shading_table32)
	{
		short value, shading_table;
		pixel32 *write;
		
		SDL_PixelFormat *fmt = &pixel_format_32;

		global_shading_table32= (pixel32 *) malloc(sizeof(pixel32)*number_of_shading_tables*NUMBER_OF_COLOR_COMPONENTS*(PIXEL32_MAXIMUM_COMPONENT+1));
		assert(global_shading_table32);
		
		write= global_shading_table32;
		for (shading_table= 0; shading_table<number_of_shading_tables; ++shading_table)
		{
			// Under SDL, the components may have different widths and different shifts
			int shift = fmt->Rshift - fmt->Rloss;
			for (value=0;value<=PIXEL32_MAXIMUM_COMPONENT;++value)
				*write++ = ((value*(shading_table))/(number_of_shading_tables-1))<<shift;
			shift = fmt->Gshift - fmt->Gloss;
			for (value=0;value<=PIXEL32_MAXIMUM_COMPONENT;++value)
				*write++ = ((value*(shading_table))/(number_of_shading_tables-1))<<shift;
			shift = fmt->Bshift - fmt->Bloss;
			for (value=0;value<=PIXEL32_MAXIMUM_COMPONENT;++value)
				*write++ = ((value*(shading_table))/(number_of_shading_tables-1))<<shift;
		}
	}
}

static bool get_next_color_run(
	struct rgb_color_value *colors,
	short color_count,
	short *start,
	short *count)
{
	bool not_done= false;
	struct rgb_color_value last_color;
	
	if (*start+*count<color_count)
	{
		*start+= *count;
		for (*count=0;*start+*count<color_count;*count+= 1)
		{
			if (*count)
			{
				if (new_color_run(colors+*start+*count, &last_color))
				{
					break;
				}
			}
			last_color= colors[*start+*count];
		}
		
		not_done= true;
	}
	
	return not_done;
}

static bool new_color_run(
	struct rgb_color_value *_new,
	struct rgb_color_value *last)
{
	if ((int32)last->red+(int32)last->green+(int32)last->blue<(int32)_new->red+(int32)_new->green+(int32)_new->blue)
	{
		return true;
	}
	else
	{
		return false;
	}
}

static int32 get_shading_table_size(
	short collection_code)
{
	int32 size;
	
	switch (bit_depth)
	{
		case 8: size= number_of_shading_tables*shading_table_size; break;
		case 16: size= number_of_shading_tables*shading_table_size; break;
		case 32: size= number_of_shading_tables*shading_table_size; break;
		default:
			assert(false);
			break;
	}
	
	return size;
}

/* --------- light enhancement goggles */

enum /* collection tint colors */
{
	_tint_collection_red,
	_tint_collection_green,
	_tint_collection_blue,
	_tint_collection_yellow,
	NUMBER_OF_TINT_COLORS
};

struct tint_color8_data
{
	short start, count;
};

static struct rgb_color tint_colors16[NUMBER_OF_TINT_COLORS]=
{
	{65535, 0, 0},
	{0, 65535, 0},
	{0, 0, 65535},
	{65535, 65535, 0},
};

static struct tint_color8_data tint_colors8[NUMBER_OF_TINT_COLORS]=
{
	{45, 13},
	{32, 13},
	{96, 13},
	{83, 13},
};


// LP addition to make it more generic;
// the ultimate in this would be to make every collection
// have its own infravision tint.
static short CollectionTints[NUMBER_OF_COLLECTIONS] = 
{
	// Interface
	NONE,
	// Weapons in hand
	_tint_collection_yellow,
	// Juggernaut, tick
	_tint_collection_red,
	_tint_collection_red,
	// Explosion effects
	_tint_collection_yellow,
	// Hunter	
	_tint_collection_red,
	// Player
	_tint_collection_yellow,
	// Items
	_tint_collection_green,
	// Trooper, Pfhor, S'pht'Kr, F'lickta
	_tint_collection_red,
	_tint_collection_red,
	_tint_collection_red,
	_tint_collection_red,
	// Bob and VacBobs
	_tint_collection_yellow,
	_tint_collection_yellow,
	// Enforcer, Drone
	_tint_collection_red,
	_tint_collection_red,
	// S'pht
	_tint_collection_blue,
	// Walls
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	// Scenery
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	// Landscape
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	_tint_collection_blue,
	// Cyborg
	_tint_collection_red
};


static void build_collection_tinting_table(
	struct rgb_color_value *colors,
	short color_count,
	short collection_index,
	bool is_opengl)
{
	struct collection_definition *collection= get_collection_definition(collection_index);
	if (!collection) return;
	
	void *tint_table= get_collection_tint_tables(collection_index, 0);
	short tint_color;

	/* get the tint color */
	// LP change: look up a table
	tint_color = CollectionTints[collection_index];
	// Idiot-proofing:
	if (tint_color >= NUMBER_OF_TINT_COLORS)
		tint_color = NONE;
	else
		tint_color = MAX(tint_color,NONE);

	/* build the tint table */	
	if (tint_color!=NONE)
	{
		// LP addition: OpenGL support
		rgb_color &Color = tint_colors16[tint_color];
#ifdef HAVE_OPENGL
		OGL_SetInfravisionTint(collection_index,true,Color.red/65535.0F,Color.green/65535.0F,Color.blue/65535.0F);
#endif
		switch (bit_depth)
		{
			case 8:
				build_tinting_table8(colors, color_count, (unsigned char *)tint_table, tint_colors8[tint_color].start, tint_colors8[tint_color].count);
				break;
			case 16:
				build_tinting_table16(colors, color_count, (pixel16 *)tint_table, tint_colors16+tint_color);
				break;
			case 32:
				build_tinting_table32(colors, color_count, (pixel32 *)tint_table, tint_colors16+tint_color, is_opengl);
				break;
		}
	}
	else
	{
		// LP addition: OpenGL support
#ifdef HAVE_OPENGL
		OGL_SetInfravisionTint(collection_index,false,1,1,1);
#endif
	}
}

static void build_tinting_table8(
	struct rgb_color_value *colors,
	short color_count,
	pixel8 *tint_table,
	short tint_start,
	short tint_count)
{
	short start, count;
	
	start= count= 0;
	while (get_next_color_run(colors, color_count, &start, &count))
	{
		short i;

		for (i=0; i<count; ++i)
		{
			short adjust= start ? 0 : 1;
			short value= (i*(tint_count+adjust))/count;
			
			value= (value>=tint_count) ? iBLACK : tint_start + value;
			tint_table[start+i]= value;
		}
	}
}

// Return intensity(base)*tint, with M2-style rounding behavior
static rgb_color m2_apply_tint(rgb_color_value base, rgb_color tint)
{
	const uint16 base_mag = (int32{base.red} + base.green + base.blue) / 3;
	auto scale = [base_mag](uint16 comp) { return uint16(int32(1LL*base_mag*comp) / 65535); };
	return {scale(tint.red), scale(tint.green), scale(tint.blue)};
}

static void build_tinting_table16(
	struct rgb_color_value *colors,
	short color_count,
	pixel16 *tint_table,
	struct rgb_color *tint_color)
{
	short i;

	SDL_PixelFormat *fmt = &pixel_format_16;

	for (i= 0; i<color_count; ++i, ++colors)
	{
		const rgb_color tinted_color = m2_apply_tint(*colors, *tint_color);
		
		// Find optimal pixel value for video display
		*tint_table++ = SDL_MapRGB(fmt, tinted_color.red >> 8, tinted_color.green >> 8, tinted_color.blue >> 8);
	}
}

static void build_tinting_table32(
	struct rgb_color_value *colors,
	short color_count,
	pixel32 *tint_table,
	struct rgb_color *tint_color,
	bool is_opengl)
{
	short i;

	SDL_PixelFormat *fmt = &pixel_format_32;

	for (i= 0; i<color_count; ++i, ++colors)
	{
		const rgb_color tinted_color = m2_apply_tint(*colors, *tint_color);
		
		// Find optimal pixel value for video display
		if (!is_opengl)
			*tint_table++ = SDL_MapRGB(fmt, tinted_color.red >> 8, tinted_color.green >> 8, tinted_color.blue >> 8);
		else
		// Mac xRGB 8888 pixel format
			*tint_table++ = RGBCOLOR_TO_PIXEL32(tinted_color.red, tinted_color.green, tinted_color.blue);
	}
}


/* ---------- collection accessors */
// Some originally from shapes_macintosh.c

static struct collection_header *get_collection_header(
	short collection_index)
{
	// This one is intended to bomb because collection indices can only be from 1 to 31,
	// short of drastic changes in how collection indices are specified (a bigger structure
	// than shape_descriptor, for example).
	collection_header *header = GetMemberWithBounds(collection_headers,collection_index,MAXIMUM_COLLECTIONS);
	vassert(header,csprintf(temporary,"Collection index out of range: %d",collection_index));
	
	return header;
	
	/*
	assert(collection_index>=0 && collection_index<MAXIMUM_COLLECTIONS);
	
	return collection_headers + collection_index;
	*/
}

/*static*/ struct collection_definition *get_collection_definition(
	short collection_index)
{
	return get_collection_header(collection_index)->collection;
}

static struct rgb_color_value *get_collection_colors(
	short collection_index,
	short clut_number)
{
	collection_definition *definition = get_collection_definition(collection_index);
	if (!definition) return NULL;
	if (!(clut_number >= 0 && clut_number < definition->clut_count))
		return NULL;
	
#ifdef A1_N64
	if (definition->color_tables.empty()) return NULL;	// (Infinity on 4 MB: given back once loaded)
#endif
	return &definition->color_tables[clut_number * definition->color_count];
}

struct rgb_color_value *get_collection_colors(
	short collection_index,
	short clut_number,
	int &num_colors)
{
	collection_definition *definition = get_collection_definition(collection_index);
	if (!definition) return NULL;
	if (!(clut_number >=0 && clut_number < definition->clut_count)) return NULL;
	num_colors = definition->color_count;
#ifdef A1_N64
	if (definition->color_tables.empty()) return NULL;	// (Infinity on 4 MB: given back once loaded)
#endif
	return &definition->color_tables[clut_number * definition->color_count];
}

static struct high_level_shape_definition *get_high_level_shape_definition(
	short collection_index,
	short high_level_shape_index)
{
	struct collection_definition *definition = get_collection_definition(collection_index);
	if (!definition) return NULL;

	if (!(high_level_shape_index >= 0 && high_level_shape_index<definition->high_level_shapes.size()))
		return NULL;
	
	if (definition->high_level_shapes[high_level_shape_index].empty())
		return NULL;

	return (high_level_shape_definition *) &definition->high_level_shapes[high_level_shape_index][0];
}

struct low_level_shape_definition *get_low_level_shape_definition(
	short collection_index,
	short low_level_shape_index)
{
	collection_definition *definition = get_collection_definition(collection_index);
	if (!definition) return NULL;
	if (low_level_shape_index >= 0 && low_level_shape_index < definition->low_level_shapes.size())
	{
		return &definition->low_level_shapes[low_level_shape_index];
	}
	else
		return NULL;
}

static struct bitmap_definition *get_bitmap_definition(
	short collection_index,
	short bitmap_index)
{
	collection_definition *definition = get_collection_definition(collection_index);
	if (!definition) return NULL;
	if (!(bitmap_index >= 0 && bitmap_index < definition->bitmaps.size()))
		return NULL;
	
	if (definition->bitmaps[bitmap_index].empty())
		return NULL;

	return (bitmap_definition *) &definition->bitmaps[bitmap_index][0];
}

static void *get_collection_shading_tables(
	short collection_index,
	short clut_index)
{
	void *shading_tables= get_collection_header(collection_index)->shading_tables.data();

	shading_tables = (uint8 *)shading_tables + clut_index*get_shading_table_size(collection_index);
	
	return shading_tables;
}

static void *get_collection_tint_tables(
	short collection_index,
	short tint_index)
{
	struct collection_definition *definition= get_collection_definition(collection_index);
	if (!definition) return NULL;
	
	void *tint_table= get_collection_header(collection_index)->shading_tables.data();

	tint_table = (uint8 *)tint_table + get_shading_table_size(collection_index)*definition->clut_count + shading_table_size*tint_index;
	
	return tint_table;
}

// LP additions:

// Whether or not collection is present
bool is_collection_present(short collection_index)
{
	collection_header *CollHeader = get_collection_header(collection_index);
	if (!CollHeader) return false;
	return collection_loaded(CollHeader);
}

// Number of texture frames in a collection (good for wall-texture error checking)
short get_number_of_collection_frames(short collection_index)
{
	struct collection_definition *Collection = get_collection_definition(collection_index);
	if (!Collection) return 0;
	return Collection->low_level_shape_count;
}

// Number of bitmaps in a collection (good for allocating texture information for OpenGL)
short get_number_of_collection_bitmaps(short collection_index)
{
	struct collection_definition *Collection = get_collection_definition(collection_index);
	if (!Collection) return 0;
	return Collection->bitmap_count;
}

// Which bitmap index for a frame (good for OpenGL texture rendering)
short get_bitmap_index(short collection_index, short low_level_shape_index)
{
	struct low_level_shape_definition *low_level_shape= get_low_level_shape_definition(collection_index, low_level_shape_index);
	if (!low_level_shape) return NONE;
	return low_level_shape->bitmap_index;
}


// XML elements for parsing infravision specification
short *OriginalCollectionTints = NULL;
struct rgb_color *original_tint_colors16 = NULL;

void reset_mml_infravision()
{
	if (original_tint_colors16) {
		for (int i = 0; i < NUMBER_OF_TINT_COLORS; i++)
			tint_colors16[i] = original_tint_colors16[i];
		free(original_tint_colors16);
		original_tint_colors16 = NULL;
	}

	if (OriginalCollectionTints) {
		for (int i = 0; i < NUMBER_OF_COLLECTIONS; i++)
			CollectionTints[i] = OriginalCollectionTints[i];
		free(OriginalCollectionTints);
		OriginalCollectionTints = NULL;
	}
}

void parse_mml_infravision(const InfoTree& root)
{
	// back up old values first
	if (!original_tint_colors16) {
		original_tint_colors16 = (struct rgb_color *) malloc(sizeof(struct rgb_color) * NUMBER_OF_TINT_COLORS);
		assert(original_tint_colors16);
		for (int i = 0; i < NUMBER_OF_TINT_COLORS; i++)
			original_tint_colors16[i] = tint_colors16[i];
	}
	
	if (!OriginalCollectionTints) {
		OriginalCollectionTints = (short *) malloc(sizeof(short) * NUMBER_OF_COLLECTIONS);
		assert(OriginalCollectionTints);
		for (int i = 0; i < NUMBER_OF_COLLECTIONS; i++)
			OriginalCollectionTints[i] = CollectionTints[i];
	}

	for (const InfoTree &color : root.children_named("color"))
	{
		int16 index;
		if (!color.read_indexed("index", index, NUMBER_OF_TINT_COLORS))
			continue;
		color.read_color(tint_colors16[index]);
	}
	
	for (const InfoTree &assign : root.children_named("assign"))
	{
		int16 coll, color;
		if (!assign.read_indexed("coll", coll, NUMBER_OF_COLLECTIONS) ||
			!assign.read_indexed("color", color, NUMBER_OF_TINT_COLORS))
			continue;
		CollectionTints[coll] = color;
	}
}
