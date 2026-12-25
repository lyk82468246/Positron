/*
 * Copyright 2022 Michael Drake <tlsa@netsurf-browser.org>
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 *
 * NetSurf is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * \file
 * HTML layout implementation: display: flex.
 *
 * Layout is carried out in two stages:
 *
 * 1. + calculation of minimum / maximum box widths, and
 *    + determination of whether block level boxes will have >zero height
 *
 * 2. + layout (position and dimensions)
 *
 * In most cases the functions for the two stages are a corresponding pair
 * layout_minmax_X() and layout_X().
 */

/* Include set aligned with layout.c: private.h / layout_internal.h need the
 * dom / css / content types defined by these prerequisite headers, which the
 * upstream file relied on the build system to pre-include. */
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dom/dom.h>

#include "utils/log.h"
#include "utils/talloc.h"
#include "utils/utils.h"
#include "utils/nsoption.h"
#include "utils/corestrings.h"
#include "utils/nsurl.h"
#include "netsurf/inttypes.h"
#include "netsurf/content.h"
#include "netsurf/browser_window.h"
#include "netsurf/layout.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "css/utils.h"
#include "desktop/scrollbar.h"
#include "desktop/textarea.h"

#include "html/html.h"
#include "html/html_save.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/font.h"
#include "html/form_internal.h"
#include "html/layout.h"
#include "html/layout_internal.h"
#include "html/table.h"

/**
 * Flex item data
 */
struct flex_item_data {
	enum css_flex_basis_e basis;
	css_fixed basis_length;
	css_unit basis_unit;
	struct box *box;

	css_fixed shrink;
	css_fixed grow;

	int min_main;
	int max_main;
	int min_cross;
	int max_cross;

	int target_main_size;
	int base_size;
	int main_size;
	size_t line;

	bool freeze;
	bool min_violation;
	bool max_violation;
	bool min_content_can_shrink;
};

/**
 * Flex line data
 */
struct flex_line_data {
	int main_size;
	int cross_size;

	int used_main_size;
	int main_auto_margin_count;

	int pos;

	size_t first;
	size_t count;
	size_t in_flow_count;
	size_t frozen;
};

/**
 * Flex layout context
 */
struct flex_ctx {
	html_content *content;
	const struct box *flex;
	const css_unit_ctx *unit_len_ctx;

	int main_size;
	int cross_size;

	int available_main;
	int available_cross;
	int main_gap;
	int cross_gap;

	bool horizontal;
	bool main_reversed;
	enum css_flex_wrap_e wrap;
	enum css_justify_content_e justify_content;
	enum css_align_content_e align_content;

	struct flex_items {
		size_t count;
		struct flex_item_data *data;
	} item;

	struct flex_lines {
		size_t count;
		size_t alloc;
		struct flex_line_data *data;
	} line;
};

/**
 * Destroy a flex layout context
 *
 * \param[in] ctx  Flex layout context
 */
static void layout_flex_ctx__destroy(struct flex_ctx *ctx)
{
	if (ctx != NULL) {
		free(ctx->item.data);
		free(ctx->line.data);
		free(ctx);
	}
}

/**
 * Create a flex layout context
 *
 * \param[in] content  HTML content containing flex box
 * \param[in] flex     Box to create layout context for
 * \return flex layout context or NULL on error
 */
static struct flex_ctx *layout_flex_ctx__create(
		html_content *content,
		const struct box *flex)
{
	struct flex_ctx *ctx;

	ctx = calloc(1, sizeof(*ctx));
	if (ctx == NULL) {
		return NULL;
	}
	ctx->line.alloc = 1;

	ctx->item.count = box_count_children(flex);
	ctx->item.data = calloc(ctx->item.count, sizeof(*ctx->item.data));
	if (ctx->item.data == NULL) {
		layout_flex_ctx__destroy(ctx);
		return NULL;
	}

	ctx->line.alloc = 1;
	ctx->line.data = calloc(ctx->line.alloc, sizeof(*ctx->line.data));
	if (ctx->line.data == NULL) {
		layout_flex_ctx__destroy(ctx);
		return NULL;
	}

	ctx->flex = flex;
	ctx->content = content;
	ctx->unit_len_ctx = &content->unit_len_ctx;

	ctx->wrap = css_computed_flex_wrap(flex->style);
	ctx->justify_content = css_computed_justify_content(flex->style);
	ctx->align_content = css_computed_align_content(flex->style);
	ctx->horizontal = lh__flex_main_is_horizontal(flex);
	ctx->main_reversed = lh__flex_direction_reversed(flex);
	{
		css_fixed gap_len = 0;
		css_unit gap_unit = CSS_UNIT_PX;
		int col_gpx = 0;
		int row_gpx = 0;
		if (css_computed_column_gap(flex->style, &gap_len, &gap_unit) ==
				CSS_COLUMN_GAP_SET && gap_unit != CSS_UNIT_PCT) {
			col_gpx = FIXTOINT(css_unit_len2device_px(
					flex->style, ctx->unit_len_ctx,
					gap_len, gap_unit));
			if (col_gpx < 0) { col_gpx = 0; }
		}
		if (css_computed_column_width(flex->style, &gap_len, &gap_unit) ==
				CSS_COLUMN_WIDTH_SET && gap_unit != CSS_UNIT_PCT) {
			row_gpx = FIXTOINT(css_unit_len2device_px(
					flex->style, ctx->unit_len_ctx,
					gap_len, gap_unit));
			if (row_gpx < 0) { row_gpx = 0; }
		}
		if (ctx->horizontal) {
			ctx->main_gap = col_gpx;
			ctx->cross_gap = row_gpx;
		} else {
			ctx->main_gap = row_gpx > 0 ? row_gpx : col_gpx;
			ctx->cross_gap = col_gpx;
		}
	}

	return ctx;
}

/**
 * Find box side representing the start of flex container in main direction.
 *
 * \param[in] ctx   Flex layout context.
 * \return the start side.
 */
static enum box_side layout_flex__main_start_side(
		const struct flex_ctx *ctx)
{
	if (ctx->horizontal) {
		return (ctx->main_reversed) ? RIGHT : LEFT;
	} else {
		return (ctx->main_reversed) ? BOTTOM : TOP;
	}
}

/**
 * Find box side representing the end of flex container in main direction.
 *
 * \param[in] ctx   Flex layout context.
 * \return the end side.
 */
static enum box_side layout_flex__main_end_side(
		const struct flex_ctx *ctx)
{
	if (ctx->horizontal) {
		return (ctx->main_reversed) ? LEFT : RIGHT;
	} else {
		return (ctx->main_reversed) ? TOP : BOTTOM;
	}
}

/**
 * Perform layout on a flex item
 *
 * \param[in] ctx              Flex layout context
 * \param[in] item             Item to lay out
 * \param[in] available_width  Available width for item in pixels
 * \return true on success false on failure
 */
static bool layout_flex_item(
		const struct flex_ctx *ctx,
		const struct flex_item_data *item,
		int available_width)
{
	bool success;
	struct box *b = item->box;

	switch (b->type) {
	case BOX_BLOCK:
		success = layout_block_context(b, -1, ctx->content);
		break;
	case BOX_TABLE:
		b->float_container = b->parent;
		success = layout_table(b, available_width, ctx->content);
		b->float_container = NULL;
		break;
	case BOX_FLEX:
		b->float_container = b->parent;
		success = layout_flex(b, available_width, ctx->content);
		b->float_container = NULL;
		break;
	default:
		assert(0 && "Bad flex item back type");
		success = false;
		break;
	}

	if (!success) {
		NSLOG(flex, ERROR, "box %p: layout failed", b);
	}

	return success;
}

/**
 * Calculate an item's base and target main sizes.
 *
 * \param[in] ctx              Flex layout context
 * \param[in] item             Item to get sizes of
 * \param[in] available_width  Available width in pixels
 * \return true on success false on failure
 */
static inline bool layout_flex__base_and_main_sizes(
		const struct flex_ctx *ctx,
		struct flex_item_data *item,
		int available_width)
{
	struct box *b = item->box;
	int content_min_width = b->min_width;
	int content_max_width = b->max_width;
	int delta_outer_main = lh__delta_outer_main(ctx->flex, b);

	NSLOG(flex, DEEPDEBUG, "box %p: delta_outer_main: %i",
			b, delta_outer_main);

	if (item->basis == CSS_FLEX_BASIS_SET) {
		if (item->basis_unit == CSS_UNIT_PCT) {
			item->base_size = FPCT_OF_INT_TOINT(
					item->basis_length,
					available_width);
		} else {
			item->base_size = FIXTOINT(css_unit_len2device_px(
					b->style, ctx->unit_len_ctx,
					item->basis_length,
					item->basis_unit));
		}

	} else if (item->basis == CSS_FLEX_BASIS_AUTO) {
		item->base_size = ctx->horizontal ? b->width : b->height;
	} else {
		item->base_size = AUTO;
	}

	if (ctx->horizontal == false) {
		if (b->width == AUTO) {
			enum css_align_self_e align =
					lh__box_align_self(ctx->flex, b);
			if ((align == CSS_ALIGN_SELF_STRETCH ||
			     align == CSS_ALIGN_SELF_AUTO) &&
			    b->margin[LEFT] != AUTO &&
			    b->margin[RIGHT] != AUTO &&
			    available_width != AUTO &&
			    available_width != UNKNOWN_WIDTH) {
				b->width = available_width -
						lh__delta_outer_width(b);
				if (item->max_cross > 0 &&
				    b->width > item->max_cross) {
					b->width = item->max_cross;
				}
				if (item->min_cross > 0 &&
				    b->width < item->min_cross) {
					b->width = item->min_cross;
				}
				if (b->width < 0) {
					b->width = 0;
				}
			} else {
				b->width = min(max(content_min_width,
						available_width),
						content_max_width);
				b->width -= lh__delta_outer_width(b);
			}
		}

		if (!layout_flex_item(ctx, item, b->width)) {
			return false;
		}
	}

	if (item->base_size == AUTO) {
		if (ctx->horizontal == false) {
			item->base_size = b->height;
		} else {
			item->base_size = content_max_width - delta_outer_main;
		}
	}

	item->base_size += delta_outer_main;

	if (ctx->horizontal) {
		int auto_min = content_min_width;
		if (b->width != AUTO && b->width + delta_outer_main < auto_min) {
			auto_min = b->width + delta_outer_main;
		}
		item->base_size = min(item->base_size, available_width);
		if (item->basis != CSS_FLEX_BASIS_SET && b->width == AUTO) {
			item->base_size = max(item->base_size, auto_min);
		}
	}

	item->target_main_size = item->base_size;
	item->main_size = item->base_size;

	if (item->max_main > 0 &&
	    item->main_size > item->max_main + delta_outer_main) {
		item->main_size = item->max_main + delta_outer_main;
	}

	if (item->main_size < item->min_main + delta_outer_main) {
		item->main_size = item->min_main + delta_outer_main;
	}

	NSLOG(flex, DEEPDEBUG, "flex-item box: %p: base_size: %i, main_size %i",
			b, item->base_size, item->main_size);

	return true;
}

/**
 * Detect content whose own formatting boundary can contain horizontal
 * min-content overflow. NetSurf 3.11 has no grid layout, and its flex
 * implementation otherwise treats a descendant's min-content width as the
 * flex item's automatic minimum. That can displace the whole item instead
 * of letting a grid fallback or overflow container handle its wide child.
 */
static bool layout_flex__has_min_content_boundary(const struct box *box)
{
	const struct box *child;
	uint8_t display;
	uint8_t overflow_x;

	if (box->style != NULL) {
		display = css_computed_display(box->style, false);
		if (display == CSS_DISPLAY_GRID ||
		    display == CSS_DISPLAY_INLINE_GRID) {
			return true;
		}
		overflow_x = css_computed_overflow_x(box->style);
		if (overflow_x == CSS_OVERFLOW_AUTO ||
		    overflow_x == CSS_OVERFLOW_SCROLL) {
			return true;
		}
	}

	for (child = box->children; child != NULL; child = child->next) {
		if (layout_flex__has_min_content_boundary(child)) {
			return true;
		}
	}

	return false;
}

/**
 * Fill out all item's data in a flex container.
 *
 * \param[in] ctx              Flex layout context
 * \param[in] flex             Flex box
 * \param[in] available_width  Available width in pixels
 */
static void layout_flex_ctx__populate_item_data(
		const struct flex_ctx *ctx,
		const struct box *flex,
		int available_width)
{
	struct box *b;
	size_t i = 0;
	bool horizontal = ctx->horizontal;

	for (b = flex->children; b != NULL; b = b->next) {
		struct flex_item_data *item = &ctx->item.data[i++];

		b->float_container = b->parent;
		layout_find_dimensions(ctx->unit_len_ctx, available_width, -1,
				b, b->style, &b->width, &b->height,
				horizontal ? &item->max_main : &item->max_cross,
				horizontal ? &item->min_main : &item->min_cross,
				horizontal ? &item->max_cross : &item->max_main,
				horizontal ? &item->min_cross : &item->min_main,
				b->margin, b->padding, b->border);
		b->float_container = NULL;

		NSLOG(flex, DEEPDEBUG, "flex-item box: %p: width: %i",
				b, b->width);

		item->box = b;
		item->basis = css_computed_flex_basis(b->style,
				&item->basis_length, &item->basis_unit);

		css_computed_flex_shrink(b->style, &item->shrink);
		css_computed_flex_grow(b->style, &item->grow);
		item->min_content_can_shrink = horizontal &&
				item->shrink > 0 &&
				layout_flex__has_min_content_boundary(b);

		layout_flex__base_and_main_sizes(ctx, item, available_width);
	}
}

/**
 * Ensure context's lines array has a free space
 *
 * \param[in] ctx  Flex layout context
 * \return true on success false on out of memory
 */
static bool layout_flex_ctx__ensure_line(struct flex_ctx *ctx)
{
	struct flex_line_data *temp;
	size_t line_alloc = ctx->line.alloc * 2;

	if (ctx->line.alloc > ctx->line.count) {
		return true;
	}

	temp = realloc(ctx->line.data, sizeof(*ctx->line.data) * line_alloc);
	if (temp == NULL) {
		return false;
	}
	ctx->line.data = temp;

	memset(ctx->line.data + ctx->line.alloc, 0,
	       sizeof(*ctx->line.data) * (line_alloc - ctx->line.alloc));
	ctx->line.alloc = line_alloc;

	return true;
}

/**
 * Assigns flex items to the line and returns the line
 *
 * \param[in] ctx         Flex layout context
 * \param[in] item_index  Index to first item to assign to this line
 * \return Pointer to the new line, or NULL on error.
 */
static struct flex_line_data *layout_flex__build_line(struct flex_ctx *ctx,
		size_t item_index)
{
	enum box_side start_side = layout_flex__main_start_side(ctx);
	enum box_side end_side = layout_flex__main_end_side(ctx);
	struct flex_line_data *line;
	int used_main = 0;

	if (!layout_flex_ctx__ensure_line(ctx)) {
		return NULL;
	}

	line = &ctx->line.data[ctx->line.count];
	line->first = item_index;

	NSLOG(flex, DEEPDEBUG, "flex container %p: available main: %i",
			ctx->flex, ctx->available_main);

	while (item_index < ctx->item.count) {
		struct flex_item_data *item = &ctx->item.data[item_index];
		struct box *b = item->box;
		bool is_abs = lh__box_is_absolute(item->box);
		int gap_add = (!is_abs && line->in_flow_count > 0) ? ctx->main_gap : 0;
		int pos_main;

		pos_main = ctx->horizontal ?
				item->main_size :
				b->height + lh__delta_outer_main(ctx->flex, b);

		if (ctx->wrap == CSS_FLEX_WRAP_NOWRAP ||
		    pos_main + used_main + gap_add <= ctx->available_main ||
		    is_abs ||
		    ctx->available_main == AUTO ||
		    line->count == 0 ||
		    pos_main == 0) {
			if (is_abs == false) {
				/* With an indefinite main size, a column flex container
				 * must contribute the laid-out content height to its own
				 * auto height.  flex-basis:0 is still the item's flex base
				 * size, but it must not collapse the container while the
				 * item is being positioned from its intrinsic height. */
				if (ctx->horizontal == false &&
				    ctx->available_main == AUTO) {
					line->main_size += pos_main + gap_add;
				} else {
					line->main_size += item->main_size + gap_add;
				}
				used_main += pos_main + gap_add;
				line->in_flow_count++;

				if (b->margin[start_side] == AUTO) {
					line->main_auto_margin_count++;
				}
				if (b->margin[end_side] == AUTO) {
					line->main_auto_margin_count++;
				}
			}
			item->line = ctx->line.count;
			line->count++;
			item_index++;
		} else {
			break;
		}
	}

	if (line->count > 0) {
		ctx->line.count++;
	} else {
		NSLOG(layout, ERROR, "Failed to fit any flex items");
	}

	return line;
}

/**
 * Freeze an item on a line
 *
 * \param[in] line  Line to containing item
 * \param[in] item  Item to freeze
 */
static inline void layout_flex__item_freeze(
		struct flex_line_data *line,
		struct flex_item_data *item)
{
	item->freeze = true;
	line->frozen++;

	if (!lh__box_is_absolute(item->box)){
		line->used_main_size += item->target_main_size;
	}

	NSLOG(flex, DEEPDEBUG, "flex-item box: %p: "
			"Frozen at target_main_size: %i",
			item->box, item->target_main_size);
}

/**
 * Calculate remaining free space and unfrozen item factor sum
 *
 * \param[in]  ctx                  Flex layout context
 * \param[in]  line                 Line to calculate free space on
 * \param[out] unfrozen_factor_sum  Returns sum of unfrozen item's flex factors
 * \param[in]  initial_free_main    Initial free space in main direction
 * \param[in]  available_main       Available space in main direction
 * \param[in]  grow                 Whether to grow or shrink
 * return remaining free space on line
 */
static inline int layout_flex__remaining_free_main(
		struct flex_ctx *ctx,
		struct flex_line_data *line,
		css_fixed *unfrozen_factor_sum,
		int initial_free_main,
		int available_main,
		bool grow)
{
	size_t i;
	int remaining_free_main = available_main;
	size_t item_count = line->first + line->count;

	*unfrozen_factor_sum = 0;

	for (i = line->first; i < item_count; i++) {
		struct flex_item_data *item = &ctx->item.data[i];

		if (item->freeze) {
			remaining_free_main -= item->target_main_size;
		} else {
			remaining_free_main -= item->base_size;

			*unfrozen_factor_sum += grow ?
					item->grow : item->shrink;
		}
	}

	if (*unfrozen_factor_sum < F_1) {
		int free_space = FIXTOINT(FMUL(INTTOFIX(initial_free_main),
				*unfrozen_factor_sum));

		if (free_space < remaining_free_main) {
			remaining_free_main = free_space;
		}
	}

	NSLOG(flex, DEEPDEBUG, "Remaining free space: %i",
			remaining_free_main);

	return remaining_free_main;
}

/**
 * Clamp flex item target main size and get min/max violations
 *
 * \param[in] ctx   Flex layout context
 * \param[in] line  Line to align items on
 * return total violation in pixels
 */
static inline int layout_flex__get_min_max_violations(
		struct flex_ctx *ctx,
		struct flex_line_data *line)
{
	size_t i;

	int total_violation = 0;
	size_t item_count = line->first + line->count;

	for (i = line->first; i < item_count; i++) {
		struct flex_item_data *item = &ctx->item.data[i];
		int target_main_size = item->target_main_size;

		NSLOG(flex, DEEPDEBUG, "item %p: target_main_size: %i",
					item->box, target_main_size);

		if (item->freeze) {
			continue;
		}

		if (item->max_main > 0 &&
		    target_main_size > item->max_main) {
			target_main_size = item->max_main;
			item->max_violation = true;
			NSLOG(flex, DEEPDEBUG, "Violation: max_main: %i",
					item->max_main);
		}

		if (target_main_size < item->min_main) {
			target_main_size = item->min_main;
			item->min_violation = true;
			NSLOG(flex, DEEPDEBUG, "Violation: min_main: %i",
					item->min_main);
		}

		if (!item->min_content_can_shrink) {
			int auto_min = item->box->min_width;
			if (item->box->width != AUTO && item->box->width < auto_min) {
				auto_min = item->box->width;
			}
			if (target_main_size < auto_min) {
				target_main_size = auto_min;
				item->min_violation = true;
				NSLOG(flex, DEEPDEBUG, "Violation: box min_width: %i",
						auto_min);
			}
		}

		if (target_main_size < 0) {
			target_main_size = 0;
			item->min_violation = true;
			NSLOG(flex, DEEPDEBUG, "Violation: less than 0");
		}

		total_violation += target_main_size - item->target_main_size;
		item->target_main_size = target_main_size;
	}

	NSLOG(flex, DEEPDEBUG, "Total violation: %i", total_violation);

	return total_violation;
}

/**
 * Distribute remaining free space proportional to the flex factors.
 *
 * Remaining free space may be negative.
 *
 * \param[in] ctx                  Flex layout context
 * \param[in] line                 Line to distribute free space on
 * \param[in] unfrozen_factor_sum  Sum of unfrozen item's flex factors
 * \param[in] remaining_free_main  Remaining free space in main direction
 * \param[in] grow                 Whether to grow or shrink
 */
static inline void layout_flex__distribute_free_main(
		struct flex_ctx *ctx,
		struct flex_line_data *line,
		css_fixed unfrozen_factor_sum,
		int remaining_free_main,
		bool grow)
{
	size_t item_count = line->first + line->count;

	if (grow) {
		size_t i;
		css_fixed remainder = 0;
		for (i = line->first; i < item_count; i++) {
			struct flex_item_data *item = &ctx->item.data[i];
			css_fixed result;
			css_fixed ratio;

			if (item->freeze) {
				continue;
			}

			ratio = FDIV(item->grow, unfrozen_factor_sum);
			result = FMUL(INTTOFIX(remaining_free_main), ratio) +
					remainder;

			item->target_main_size = item->base_size +
					FIXTOINT(result);
			remainder = FIXFRAC(result);
		}
	} else {
		size_t i;
		css_fixed scaled_shrink_factor_sum = 0;
		css_fixed remainder = 0;

		for (i = line->first; i < item_count; i++) {
			struct flex_item_data *item = &ctx->item.data[i];
			css_fixed scaled_shrink_factor;

			if (item->freeze) {
				continue;
			}

			scaled_shrink_factor = FMUL(
					item->shrink,
					INTTOFIX(item->base_size));
			scaled_shrink_factor_sum += scaled_shrink_factor;
		}

		for (i = line->first; i < item_count; i++) {
			struct flex_item_data *item = &ctx->item.data[i];
			css_fixed scaled_shrink_factor;
			css_fixed result;
			css_fixed ratio;

			if (item->freeze) {
				continue;
			} else if (scaled_shrink_factor_sum == 0) {
				item->target_main_size = item->main_size;
				layout_flex__item_freeze(line, item);
				continue;
			}

			scaled_shrink_factor = FMUL(
					item->shrink,
					INTTOFIX(item->base_size));
			ratio = FDIV(scaled_shrink_factor,
			             scaled_shrink_factor_sum);
			result = FMUL(INTTOFIX(abs(remaining_free_main)),
			              ratio) + remainder;

			item->target_main_size = item->base_size -
					FIXTOINT(result);
			remainder = FIXFRAC(result);
		}
	}
}

/**
 * Resolve flexible item lengths along a line.
 *
 * See 9.7 of Tests CSS Flexible Box Layout Module Level 1.
 *
 * \param[in] ctx   Flex layout context
 * \param[in] line  Line to resolve
 * \return true on success, false on failure.
 */
static bool layout_flex__resolve_line(
		struct flex_ctx *ctx,
		struct flex_line_data *line)
{
	size_t i;
	size_t item_count = line->first + line->count;
	int available_main = ctx->available_main;
	int gap_total = (line->in_flow_count > 1) ?
			(int)(line->in_flow_count - 1) * ctx->main_gap : 0;
	int initial_free_main;
	bool grow;

	if (available_main == AUTO) {
		available_main = INT_MAX;
	}

	grow = (line->main_size < available_main);
	if (available_main != INT_MAX && gap_total > 0) {
		available_main -= gap_total;
		if (available_main < 0) {
			available_main = 0;
		}
	}
	initial_free_main = available_main;

	NSLOG(flex, DEEPDEBUG, "box %p: line %zu: first: %zu, count: %zu",
			ctx->flex, line - ctx->line.data,
			line->first, line->count);
	NSLOG(flex, DEEPDEBUG, "Line main_size: %i, available_main: %i",
			line->main_size, available_main);

	for (i = line->first; i < item_count; i++) {
		struct flex_item_data *item = &ctx->item.data[i];

		/* 3. Size inflexible items */
		if (grow) {
			if (item->grow == 0 ||
			    item->base_size > item->main_size) {
				item->target_main_size = item->main_size;
				layout_flex__item_freeze(line, item);
			}
		} else {
			if (item->shrink == 0 ||
			    item->base_size < item->main_size) {
				item->target_main_size = item->main_size;
				layout_flex__item_freeze(line, item);
			}
		}

		/* 4. Calculate initial free space */
		if (item->freeze) {
			initial_free_main -= item->target_main_size;
		} else {
			initial_free_main -= item->base_size;
		}
	}

	/* 5. Loop */
	while (line->frozen < line->count) {
		size_t i;
		css_fixed unfrozen_factor_sum;
		int remaining_free_main;
		int total_violation;

		NSLOG(flex, DEEPDEBUG, "flex-container: %p: Resolver pass",
				ctx->flex);

		/* b */
		remaining_free_main = layout_flex__remaining_free_main(ctx,
				line, &unfrozen_factor_sum, initial_free_main,
				available_main, grow);

		/* c */
		if (remaining_free_main != 0) {
			layout_flex__distribute_free_main(ctx,
					line, unfrozen_factor_sum,
					remaining_free_main, grow);
		}

		/* d */
		total_violation = layout_flex__get_min_max_violations(
				ctx, line);

		/* e */
		for (i = line->first; i < item_count; i++) {
			struct flex_item_data *item = &ctx->item.data[i];

			if (item->freeze) {
				continue;
			}

			if (total_violation == 0 ||
			    (total_violation > 0 && item->min_violation) ||
			    (total_violation < 0 && item->max_violation)) {
				layout_flex__item_freeze(line, item);
			}
		}
	}

	line->used_main_size += gap_total;
	return true;
}

/**
 * Position items along a line
 *
 * \param[in] ctx   Flex layout context
 * \param[in] line  Line to resolve
 * \return true on success, false on failure.
 */
static bool layout_flex__place_line_items_main(
		struct flex_ctx *ctx,
		struct flex_line_data *line)
{
	size_t i;
	int main_pos = ctx->flex->padding[layout_flex__main_start_side(ctx)];
	int post_multiplier = ctx->main_reversed ? 0 : 1;
	int pre_multiplier = ctx->main_reversed ? -1 : 0;
	size_t item_count = line->first + line->count;
	int extra_remainder = 0;
	int extra = 0;
	int lead_offset = 0;
	int jc_gap = 0;
	int jc_gap_rem = 0;
	size_t placed_in_flow = 0;

	if (ctx->main_reversed) {
		/* Box width/height is the content size. For a reversed main axis,
		 * start at the far content edge: leading padding plus content size.
		 * Subtracting the opposite padding here shifts every row-reverse /
		 * column-reverse item outside the leading edge. */
		main_pos = lh__box_size_main(ctx->horizontal, ctx->flex) +
				ctx->flex->padding[layout_flex__main_end_side(ctx)];
	}

	if (ctx->available_main != AUTO &&
	    ctx->available_main != UNKNOWN_WIDTH &&
	    ctx->available_main > line->used_main_size) {
		int free_space = ctx->available_main - line->used_main_size;
		if (line->main_auto_margin_count > 0) {
			extra = free_space;

			extra_remainder = extra % line->main_auto_margin_count;
			extra /= line->main_auto_margin_count;
		} else if (line->in_flow_count > 0) {
			switch (ctx->justify_content) {
			case CSS_JUSTIFY_CONTENT_FLEX_END:
				lead_offset = free_space;
				break;
			case CSS_JUSTIFY_CONTENT_CENTER:
				lead_offset = free_space / 2;
				break;
			case CSS_JUSTIFY_CONTENT_SPACE_BETWEEN:
				if (line->in_flow_count > 1) {
					jc_gap = free_space / (int)(line->in_flow_count - 1);
					jc_gap_rem = free_space % (int)(line->in_flow_count - 1);
				}
				break;
			case CSS_JUSTIFY_CONTENT_SPACE_AROUND:
				jc_gap = free_space / (int)line->in_flow_count;
				jc_gap_rem = free_space % (int)line->in_flow_count;
				lead_offset = jc_gap / 2;
				break;
			case CSS_JUSTIFY_CONTENT_SPACE_EVENLY:
				jc_gap = free_space / (int)(line->in_flow_count + 1);
				jc_gap_rem = free_space % (int)(line->in_flow_count + 1);
				lead_offset = jc_gap;
				break;
			default:
				break;
			}
		}
	}
	if (lead_offset != 0) {
		main_pos += ctx->main_reversed ? -lead_offset : lead_offset;
	}

	for (i = line->first; i < item_count; i++) {
		enum box_side main_end = ctx->horizontal ? RIGHT : BOTTOM;
		enum box_side main_start = ctx->horizontal ? LEFT : TOP;
		struct flex_item_data *item = &ctx->item.data[i];
		struct box *b = item->box;
		int extra_total = 0;
		int extra_post = 0;
		int extra_pre = 0;
		int box_size_main;
		int *box_pos_main;

		if (ctx->horizontal) {
			b->width = item->target_main_size -
					lh__delta_outer_width(b);

			if (!layout_flex_item(ctx, item, b->width)) {
				return false;
			}
		}

		box_size_main = lh__box_size_main(ctx->horizontal, b);
		box_pos_main = ctx->horizontal ? &b->x : &b->y;

		if (!lh__box_is_absolute(b)) {
			if (placed_in_flow > 0) {
				int step_gap = ctx->main_gap + jc_gap;
				if (jc_gap_rem > 0) {
					step_gap++;
					jc_gap_rem--;
				}
				main_pos += ctx->main_reversed ? -step_gap : step_gap;
			}
			if (b->margin[main_start] == AUTO) {
				extra_pre = extra + extra_remainder;
			}
			if (b->margin[main_end] == AUTO) {
				extra_post = extra + extra_remainder;
			}
			extra_total = extra_pre + extra_post;

			main_pos += pre_multiplier *
					(extra_total + box_size_main +
					 lh__delta_outer_main(ctx->flex, b));
		}

		*box_pos_main = main_pos + lh__non_auto_margin(b, main_start) +
				extra_pre + b->border[main_start].width;

		if (!lh__box_is_absolute(b)) {
			int cross_size;
			int box_size_cross = lh__box_size_cross(
					ctx->horizontal, b);

			main_pos += post_multiplier *
					(extra_total + box_size_main +
					 lh__delta_outer_main(ctx->flex, b));
			placed_in_flow++;

			cross_size = box_size_cross + lh__delta_outer_cross(
					ctx->flex, b);
			if (line->cross_size < cross_size) {
				line->cross_size = cross_size;
			}
		}
	}

	return true;
}

/**
 * Collect items onto lines and place items along the lines
 *
 * \param[in] ctx   Flex layout context
 * \return true on success, false on failure.
 */
static bool layout_flex__collect_items_into_lines(
		struct flex_ctx *ctx)
{
	size_t pos = 0;

	while (pos < ctx->item.count) {
		struct flex_line_data *line;

		line = layout_flex__build_line(ctx, pos);
		if (line == NULL) {
			return false;
		}

		pos += line->count;

		NSLOG(flex, DEEPDEBUG, "flex-container: %p: "
				"fitted: %zu (total: %zu/%zu)",
				ctx->flex, line->count,
				pos, ctx->item.count);

		if (!layout_flex__resolve_line(ctx, line)) {
			return false;
		}

		if (!layout_flex__place_line_items_main(ctx, line)) {
			return false;
		}

		ctx->cross_size += line->cross_size;
		if (ctx->main_size < line->main_size) {
			ctx->main_size = line->main_size;
		}
	}

	if (ctx->line.count > 1 && ctx->cross_gap > 0) {
		ctx->cross_size += (int)(ctx->line.count - 1) * ctx->cross_gap;
	}

	/* CSS Flexbox §9.4 Step 8: a single-line flex container with a definite
	 * cross size gives its sole line the container's inner cross size so
	 * one overflowing child does not stretch sibling items off-screen. */
	if (ctx->wrap == CSS_FLEX_WRAP_NOWRAP &&
	    ctx->available_cross != AUTO &&
	    ctx->available_cross != UNKNOWN_WIDTH &&
	    ctx->line.count == 1) {
		ctx->line.data[0].cross_size = ctx->available_cross;
		ctx->cross_size = ctx->available_cross;
	}

	return true;
}

/**
 * Align items on a line.
 *
 * \param[in] ctx    Flex layout context
 * \param[in] line   Line to align items on
 * \param[in] extra  Extra line width in pixels
 */
static void layout_flex__place_line_items_cross(struct flex_ctx *ctx,
		struct flex_line_data *line, int extra)
{
	size_t i;
	enum box_side cross_start = ctx->horizontal ? TOP : LEFT;
	size_t item_count = line->first + line->count;

	for (i = line->first; i < item_count; i++) {
		struct flex_item_data *item = &ctx->item.data[i];
		struct box *b = item->box;
		int cross_free_space;
		int *box_size_cross;
		int *box_pos_cross;

		box_pos_cross = ctx->horizontal ? &b->y : &b->x;
		box_size_cross = lh__box_size_cross_ptr(ctx->horizontal, b);

		cross_free_space = line->cross_size + extra - *box_size_cross -
				lh__delta_outer_cross(ctx->flex, b);

		switch (lh__box_align_self(ctx->flex, b)) {
		default:
			/* Fall through. */
		case CSS_ALIGN_SELF_STRETCH:
			if (lh__box_size_cross_is_auto(ctx->horizontal, b) &&
			    cross_free_space != 0) {
				int next_cross = *box_size_cross +
						cross_free_space;
				if (item->max_cross > 0 &&
				    next_cross > item->max_cross) {
					next_cross = item->max_cross;
				}
				if (item->min_cross > 0 &&
				    next_cross < item->min_cross) {
					next_cross = item->min_cross;
				}
				if (next_cross < 0) {
					next_cross = 0;
				}
				if (next_cross != *box_size_cross) {
					*box_size_cross = next_cross;
					/* Relayout children for stretch. */
					if (!layout_flex_item(ctx, item,
							b->width)) {
						return;
					}
				}
			}
			/* Fall through. */
		case CSS_ALIGN_SELF_FLEX_START:
			*box_pos_cross = ctx->flex->padding[cross_start] +
					line->pos +
					lh__non_auto_margin(b, cross_start) +
					b->border[cross_start].width;
			break;

		case CSS_ALIGN_SELF_FLEX_END:
			*box_pos_cross = ctx->flex->padding[cross_start] +
					line->pos + cross_free_space +
					lh__non_auto_margin(b, cross_start) +
					b->border[cross_start].width;
			break;

		case CSS_ALIGN_SELF_BASELINE:
			/* Fall through. */
		case CSS_ALIGN_SELF_CENTER:
			*box_pos_cross = ctx->flex->padding[cross_start] +
					line->pos + cross_free_space / 2 +
					lh__non_auto_margin(b, cross_start) +
					b->border[cross_start].width;
			break;
		}
	}
}

/**
 * Place the lines and align the items on the line.
 *
 * \param[in] ctx  Flex layout context
 */
static void layout_flex__place_lines(struct flex_ctx *ctx)
{
	size_t i;
	bool reversed = ctx->wrap == CSS_FLEX_WRAP_WRAP_REVERSE;
	int line_pos = reversed ? ctx->cross_size : 0;
	int post_multiplier = reversed ? 0 : 1;
	int pre_multiplier = reversed ? -1 : 0;
	int extra_remainder = 0;
	int extra = 0;
	int lead_cross = 0;
	int ac_gap = 0;
	int ac_gap_rem = 0;

	if (ctx->available_cross != AUTO &&
	    ctx->available_cross > ctx->cross_size &&
	    ctx->line.count > 0) {
		int free_cross = ctx->available_cross - ctx->cross_size;
		switch (ctx->align_content) {
		case CSS_ALIGN_CONTENT_FLEX_START:
			break;
		case CSS_ALIGN_CONTENT_FLEX_END:
			lead_cross = free_cross;
			break;
		case CSS_ALIGN_CONTENT_CENTER:
			lead_cross = free_cross / 2;
			break;
		case CSS_ALIGN_CONTENT_SPACE_BETWEEN:
			if (ctx->line.count > 1) {
				ac_gap = free_cross / (int)(ctx->line.count - 1);
				ac_gap_rem = free_cross % (int)(ctx->line.count - 1);
			}
			break;
		case CSS_ALIGN_CONTENT_SPACE_AROUND:
			ac_gap = free_cross / (int)ctx->line.count;
			ac_gap_rem = free_cross % (int)ctx->line.count;
			lead_cross = ac_gap / 2;
			break;
		case CSS_ALIGN_CONTENT_SPACE_EVENLY:
			ac_gap = free_cross / (int)(ctx->line.count + 1);
			ac_gap_rem = free_cross % (int)(ctx->line.count + 1);
			lead_cross = ac_gap;
			break;
		case CSS_ALIGN_CONTENT_STRETCH:
		default:
			extra = free_cross / (int)ctx->line.count;
			extra_remainder = free_cross % (int)ctx->line.count;
			break;
		}
	}
	if (lead_cross != 0) {
		line_pos += reversed ? -lead_cross : lead_cross;
	}

	for (i = 0; i < ctx->line.count; i++) {
		struct flex_line_data *line = &ctx->line.data[i];
		int line_extra = extra + (extra_remainder > 0 ? 1 : 0);

		if (i > 0) {
			int step_cross = ctx->cross_gap + ac_gap;
			if (ac_gap_rem > 0) {
				step_cross++;
				ac_gap_rem--;
			}
			line_pos += reversed ? -step_cross : step_cross;
		}
		line_pos += pre_multiplier * line->cross_size;
		line->pos = line_pos;
		line_pos += post_multiplier * (line->cross_size + line_extra);

		layout_flex__place_line_items_cross(ctx, line, line_extra);

		if (extra_remainder > 0) {
			extra_remainder--;
		}
	}
}

/* ------------------------------------------------------------------ */
/* Bounded CSS Grid layout (display: grid / inline-grid)              */
/* Decodes track templates and placement lowered via pcore_css_values */
/* into unused non-inherited LibCSS properties (counter-reset,        */
/* counter-increment, column-count, column-width + column-gap).       */
/* ------------------------------------------------------------------ */

#define PGRID_MAX_COLS   16
#define PGRID_MAX_ROWS   128
#define PGRID_MAX_ITEMS  256

enum pgrid_atom_kind {
	PGRID_ATOM_NONE = 0,
	PGRID_ATOM_PX,
	PGRID_ATOM_REM,
	PGRID_ATOM_EM,
	PGRID_ATOM_PCT,
	PGRID_ATOM_VW,
	PGRID_ATOM_FR,
	PGRID_ATOM_AUTO
};

struct pgrid_track_def {
	enum pgrid_atom_kind min_kind;
	int min_val; /* scaled x100 */
	enum pgrid_atom_kind max_kind;
	int max_val; /* scaled x100 */
	int width;
};

struct pgrid_item_rec {
	struct box *box;
	int col;
	int col_span;
	int row;
	int row_span;
	int exp_col_start;
	int exp_col_end;
	int exp_col_is_span;
	int exp_row_start;
	int exp_row_end;
	int exp_row_is_span;
	int placed;
	int natural_height;
	int border_box_height;
	int min_h;
	int max_h;
	int decl_h;
};

static int pgrid_decode_line8(int enc)
{
	if (enc <= 0) {
		return 0;
	}
	if (enc <= 127) {
		return enc;
	}
	return 127 - enc; /* negative line index: 128 -> -1, 129 -> -2 */
}

static int pgrid_resolve_line(int line, int num_tracks)
{
	if (line > 0) {
		return line - 1;
	}
	if (line < 0) {
		int idx = num_tracks + 1 + line;
		return idx < 0 ? 0 : idx;
	}
	return 0;
}

static int pgrid_parse_atom_tag(const char *s, size_t n, int *out_is_min,
		enum pgrid_atom_kind *out_kind)
{
	const char *u;
	size_t ulen;

	if (n < 6 || memcmp(s, "__pg_", 5) != 0) {
		return 0;
	}
	u = s + 5;
	ulen = n - 5;
	*out_is_min = 0;
	if (ulen >= 2 && u[0] == 'm') {
		*out_is_min = 1;
		u++;
		ulen--;
	}
	if (ulen == 2 && memcmp(u, "fr", 2) == 0) {
		*out_kind = PGRID_ATOM_FR;
		return 1;
	}
	if (ulen == 2 && memcmp(u, "px", 2) == 0) {
		*out_kind = PGRID_ATOM_PX;
		return 1;
	}
	if (ulen == 3 && memcmp(u, "rem", 3) == 0) {
		*out_kind = PGRID_ATOM_REM;
		return 1;
	}
	if (ulen == 2 && memcmp(u, "em", 2) == 0) {
		*out_kind = PGRID_ATOM_EM;
		return 1;
	}
	if (ulen == 3 && memcmp(u, "pct", 3) == 0) {
		*out_kind = PGRID_ATOM_PCT;
		return 1;
	}
	if (ulen == 2 && memcmp(u, "vw", 2) == 0) {
		*out_kind = PGRID_ATOM_VW;
		return 1;
	}
	if (ulen == 4 && memcmp(u, "auto", 4) == 0) {
		*out_kind = PGRID_ATOM_AUTO;
		return 1;
	}
	return 0;
}

static int pgrid_atom_to_px(enum pgrid_atom_kind kind, int val_x100,
		int avail_w, const struct box *grid,
		const css_unit_ctx *unit_ctx)
{
	css_fixed len;
	int px;

	if (val_x100 <= 0) {
		return 0;
	}
	switch (kind) {
	case PGRID_ATOM_PX:
		len = FDIV(INTTOFIX(val_x100), INTTOFIX(100));
		px = FIXTOINT(css_unit_len2device_px(grid->style, unit_ctx,
				len, CSS_UNIT_PX));
		return px > 0 ? px : 0;
	case PGRID_ATOM_REM:
		len = FDIV(INTTOFIX(val_x100), INTTOFIX(100));
		px = FIXTOINT(css_unit_len2device_px(grid->style, unit_ctx,
				len, CSS_UNIT_REM));
		return px > 0 ? px : 0;
	case PGRID_ATOM_EM:
		len = FDIV(INTTOFIX(val_x100), INTTOFIX(100));
		px = FIXTOINT(css_unit_len2device_px(grid->style, unit_ctx,
				len, CSS_UNIT_EM));
		return px > 0 ? px : 0;
	case PGRID_ATOM_VW:
		len = FDIV(INTTOFIX(val_x100), INTTOFIX(100));
		px = FIXTOINT(css_unit_len2device_px(grid->style, unit_ctx,
				len, CSS_UNIT_VW));
		return px > 0 ? px : 0;
	case PGRID_ATOM_PCT:
		if (avail_w <= 0) {
			return 0;
		}
		return (int) (((long) avail_w * (long) val_x100) / 10000L);
	default:
		return 0;
	}
}

static int pgrid_decode_tracks(const struct box *grid, int avail_w,
		int col_gap, int in_flow_count, const css_unit_ctx *unit_ctx,
		struct pgrid_track_def *tracks)
{
	const css_computed_counter *arr = NULL;
	uint8_t cr_type;
	int count = 0;
	int auto_mode = 0; /* 1=auto-fill, 2=auto-fit */
	int i;

	if (grid->style != NULL) {
		cr_type = css_computed_counter_reset(grid->style, &arr);
		if (cr_type == CSS_COUNTER_RESET_NAMED && arr != NULL) {
			enum pgrid_atom_kind pending_min_kind = PGRID_ATOM_NONE;
			int pending_min_val = 0;
			for (i = 0; arr[i].name != NULL && count < PGRID_MAX_COLS; i++) {
				const char *nm = lwc_string_data(arr[i].name);
				size_t nlen = lwc_string_length(arr[i].name);
				int is_min = 0;
				enum pgrid_atom_kind kind = PGRID_ATOM_NONE;
				int raw_v = FIXTOINT(arr[i].value);

				if (nlen == 10 && memcmp(nm, "__pg_afill", 10) == 0) {
					auto_mode = 1;
					continue;
				}
				if (nlen == 9 && memcmp(nm, "__pg_afit", 9) == 0) {
					auto_mode = 2;
					continue;
				}
				if (!pgrid_parse_atom_tag(nm, nlen, &is_min, &kind)) {
					continue;
				}
				if (is_min) {
					pending_min_kind = kind;
					pending_min_val = raw_v;
				} else {
					tracks[count].min_kind = pending_min_kind;
					tracks[count].min_val = pending_min_val;
					tracks[count].max_kind = kind;
					tracks[count].max_val = raw_v;
					tracks[count].width = 0;
					pending_min_kind = PGRID_ATOM_NONE;
					pending_min_val = 0;
					count++;
				}
			}
		}
	}

	if (auto_mode != 0 && count == 1) {
		struct pgrid_track_def tmpl = tracks[0];
		int min_px = 0;
		int reps = 1;

		if (tmpl.min_kind != PGRID_ATOM_NONE &&
				tmpl.min_kind != PGRID_ATOM_AUTO &&
				tmpl.min_kind != PGRID_ATOM_FR) {
			min_px = pgrid_atom_to_px(tmpl.min_kind, tmpl.min_val,
					avail_w, grid, unit_ctx);
		} else if (tmpl.max_kind != PGRID_ATOM_AUTO &&
				tmpl.max_kind != PGRID_ATOM_FR) {
			min_px = pgrid_atom_to_px(tmpl.max_kind, tmpl.max_val,
					avail_w, grid, unit_ctx);
		}
		if (min_px > 0 && avail_w > 0) {
			reps = (avail_w + col_gap) / (min_px + col_gap);
			if (reps < 1) { reps = 1; }
			if (reps > PGRID_MAX_COLS) { reps = PGRID_MAX_COLS; }
			if (auto_mode == 2 && in_flow_count > 0 && reps > in_flow_count) {
				reps = in_flow_count;
			}
		}
		for (i = 1; i < reps; i++) {
			tracks[i] = tmpl;
		}
		count = reps;
	}

	if (count == 0) {
		tracks[0].min_kind = PGRID_ATOM_NONE;
		tracks[0].min_val = 0;
		tracks[0].max_kind = PGRID_ATOM_FR;
		tracks[0].max_val = 100;
		tracks[0].width = avail_w > 0 ? avail_w : 0;
		count = 1;
	}
	return count;
}

static void pgrid_read_item_placement(const struct box *b,
		struct pgrid_item_rec *rec)
{
	const css_computed_counter *arr = NULL;
	int32_t col_cnt = 0;
	int i;

	rec->exp_col_start = 0;
	rec->exp_col_end = 0;
	rec->exp_col_is_span = 0;
	rec->exp_row_start = 0;
	rec->exp_row_end = 0;
	rec->exp_row_is_span = 0;

	if (b->style == NULL) {
		return;
	}
	if (css_computed_counter_increment(b->style, &arr) ==
			CSS_COUNTER_INCREMENT_NAMED && arr != NULL) {
		for (i = 0; arr[i].name != NULL; i++) {
			const char *nm = lwc_string_data(arr[i].name);
			size_t nlen = lwc_string_length(arr[i].name);
			int raw_v = FIXTOINT(arr[i].value);
			if (nlen == 7 && memcmp(nm, "__pgc_s", 7) == 0) {
				rec->exp_col_start = pgrid_decode_line8(raw_v);
			} else if (nlen == 7 && memcmp(nm, "__pgc_e", 7) == 0) {
				rec->exp_col_end = pgrid_decode_line8(raw_v);
				rec->exp_col_is_span = 0;
			} else if (nlen == 8 && memcmp(nm, "__pgc_sp", 8) == 0) {
				rec->exp_col_end = raw_v > 0 ? raw_v : 1;
				rec->exp_col_is_span = 1;
			}
		}
	}
	if (css_computed_column_count(b->style, &col_cnt) ==
			CSS_COLUMN_COUNT_SET &&
			col_cnt >= 0x040000L && col_cnt <= 0x07ffffL) {
		int s_enc = (int) ((col_cnt >> 10) & 0xffL);
		int e_enc = (int) ((col_cnt >> 2) & 0xffL);
		int is_sp = (int) (col_cnt & 1L);
		rec->exp_row_start = pgrid_decode_line8(s_enc);
		rec->exp_row_end = is_sp ? (e_enc > 0 ? e_enc : 1) :
				pgrid_decode_line8(e_enc);
		rec->exp_row_is_span = is_sp;
	}
}

static bool pgrid_layout_child(struct box *b, int available_width,
		html_content *content)
{
	switch (b->type) {
	case BOX_BLOCK:
		return layout_block_context(b, -1, content);
	case BOX_TABLE:
		b->float_container = b->parent;
		if (!layout_table(b, available_width, content)) {
			b->float_container = NULL;
			return false;
		}
		b->float_container = NULL;
		return true;
	case BOX_FLEX:
	case BOX_INLINE_FLEX:
		b->float_container = b->parent;
		if (!layout_flex(b, available_width, content)) {
			b->float_container = NULL;
			return false;
		}
		b->float_container = NULL;
		return true;
	default:
		return true;
	}
}

static bool layout_grid(struct box *grid, int available_width,
		html_content *content)
{
	const css_unit_ctx *unit_ctx = &content->unit_len_ctx;
	int max_height = -1;
	int min_height = 0;
	int col_gap = 0;
	int row_gap = 0;
	int inner_w;
	int num_cols;
	int num_rows = 0;
	int total_children = 0;
	int in_flow_count = 0;
	struct pgrid_track_def tracks[PGRID_MAX_COLS];
	int col_x[PGRID_MAX_COLS];
	int row_h[PGRID_MAX_ROWS];
	int row_y[PGRID_MAX_ROWS];
	unsigned short occupied[PGRID_MAX_ROWS];
	struct pgrid_item_rec *items = NULL;
	struct box *child;
	int i, r, c;
	int total_h;
	enum css_align_items_e align_items = CSS_ALIGN_ITEMS_STRETCH;

	layout_find_dimensions(unit_ctx, available_width, -1,
			grid, grid->style, NULL, &grid->height,
			NULL, NULL, &max_height, &min_height,
			grid->margin, grid->padding, grid->border);

	inner_w = grid->width;
	if (inner_w == AUTO || inner_w == UNKNOWN_WIDTH) {
		inner_w = available_width;
	}
	if (inner_w < 0) {
		inner_w = 0;
	}

	if (grid->style != NULL) {
		css_fixed gl = 0;
		css_unit gu = CSS_UNIT_PX;
		if (css_computed_column_gap(grid->style, &gl, &gu) ==
				CSS_COLUMN_GAP_SET) {
			col_gap = FIXTOINT(css_unit_len2device_px(grid->style,
					unit_ctx, gl, gu));
			if (col_gap < 0) { col_gap = 0; }
		}
		if (css_computed_column_width(grid->style, &gl, &gu) ==
				CSS_COLUMN_WIDTH_SET) {
			row_gap = FIXTOINT(css_unit_len2device_px(grid->style,
					unit_ctx, gl, gu));
			if (row_gap < 0) { row_gap = 0; }
		}
		align_items = css_computed_align_items(grid->style);
	}

	for (child = grid->children; child != NULL; child = child->next) {
		total_children++;
		if (!lh__box_is_absolute(child)) {
			in_flow_count++;
		}
	}
	if (in_flow_count == 0) {
		if (grid->height == AUTO) {
			grid->height = 0;
		}
		if (max_height >= 0 && grid->height > max_height) {
			grid->height = max_height;
		}
		if (min_height > 0 && grid->height < min_height) {
			grid->height = min_height;
		}
		return true;
	}
	if (in_flow_count > PGRID_MAX_ITEMS) {
		in_flow_count = PGRID_MAX_ITEMS;
	}

	memset(tracks, 0, sizeof(tracks));
	num_cols = pgrid_decode_tracks(grid, inner_w, col_gap, in_flow_count,
			unit_ctx, tracks);

	items = (struct pgrid_item_rec *) calloc((size_t) in_flow_count,
			sizeof(*items));
	if (items == NULL) {
		return false;
	}

	i = 0;
	for (child = grid->children; child != NULL && i < in_flow_count;
			child = child->next) {
		if (lh__box_is_absolute(child)) {
			continue;
		}
		items[i].box = child;
		pgrid_read_item_placement(child, &items[i]);
		i++;
	}

	/* Place items on the bounded occupancy grid. */
	memset(occupied, 0, sizeof(occupied));
	/* Pass 1: items with explicit column or explicit row placement. */
	for (i = 0; i < in_flow_count; i++) {
		int cs = items[i].exp_col_start;
		int ce = items[i].exp_col_end;
		int rs = items[i].exp_row_start;
		int re = items[i].exp_row_end;
		int col_idx = 0;
		int col_sp = 1;
		int row_idx = -1;
		int row_sp = 1;

		if (cs == 0 && rs == 0) {
			continue;
		}
		if (cs != 0) {
			col_idx = pgrid_resolve_line(cs, num_cols);
			if (items[i].exp_col_is_span) {
				col_sp = ce > 0 ? ce : 1;
			} else if (ce != 0) {
				int end_idx = pgrid_resolve_line(ce, num_cols);
				col_sp = end_idx - col_idx;
				if (col_sp < 1) { col_sp = 1; }
			}
			if (col_idx >= num_cols) { col_idx = num_cols - 1; }
			if (col_idx + col_sp > num_cols) {
				col_sp = num_cols - col_idx;
			}
		} else if (items[i].exp_col_is_span && ce > 0) {
			col_sp = ce <= num_cols ? ce : num_cols;
		}
		if (rs != 0) {
			row_idx = rs > 0 ? (rs - 1) : 0;
			if (items[i].exp_row_is_span) {
				row_sp = re > 0 ? re : 1;
			} else if (re != 0 && re > rs) {
				row_sp = re - rs;
			}
			if (row_idx >= PGRID_MAX_ROWS) { row_idx = PGRID_MAX_ROWS - 1; }
			if (row_idx + row_sp > PGRID_MAX_ROWS) {
				row_sp = PGRID_MAX_ROWS - row_idx;
			}
		} else if (items[i].exp_row_is_span && re > 0) {
			row_sp = re <= PGRID_MAX_ROWS ? re : PGRID_MAX_ROWS;
		}

		if (row_idx < 0) {
			/* Explicit column only: find first row with free span. */
			unsigned short mask = 0;
			for (c = col_idx; c < col_idx + col_sp; c++) {
				mask |= (unsigned short) (1U << c);
			}
			row_idx = PGRID_MAX_ROWS - 1;
			for (r = 0; r + row_sp <= PGRID_MAX_ROWS; r++) {
				int free_ok = 1;
				int rr;
				for (rr = r; rr < r + row_sp; rr++) {
					if ((occupied[rr] & mask) != 0) {
						free_ok = 0;
						break;
					}
				}
				if (free_ok) {
					row_idx = r;
					break;
				}
			}
		}
		items[i].col = col_idx;
		items[i].col_span = col_sp;
		items[i].row = row_idx;
		items[i].row_span = row_sp;
		items[i].placed = 1;
		for (r = row_idx; r < row_idx + row_sp && r < PGRID_MAX_ROWS; r++) {
			for (c = col_idx; c < col_idx + col_sp && c < PGRID_MAX_COLS; c++) {
				occupied[r] |= (unsigned short) (1U << c);
			}
		}
		if (row_idx + row_sp > num_rows) {
			num_rows = row_idx + row_sp;
		}
	}
	/* Pass 2: auto-placed items scan row-major for first free span. */
	for (i = 0; i < in_flow_count; i++) {
		int col_sp = 1;
		int row_sp = 1;
		int found = 0;
		if (items[i].placed) {
			continue;
		}
		if (items[i].exp_col_is_span && items[i].exp_col_end > 0) {
			col_sp = items[i].exp_col_end;
			if (col_sp > num_cols) { col_sp = num_cols; }
		}
		if (items[i].exp_row_is_span && items[i].exp_row_end > 0) {
			row_sp = items[i].exp_row_end;
			if (row_sp > PGRID_MAX_ROWS) { row_sp = PGRID_MAX_ROWS; }
		}
		for (r = 0; r + row_sp <= PGRID_MAX_ROWS && !found; r++) {
			for (c = 0; c + col_sp <= num_cols && !found; c++) {
				unsigned short mask = 0;
				int k, rr;
				int free_ok = 1;
				for (k = c; k < c + col_sp; k++) {
					mask |= (unsigned short) (1U << k);
				}
				for (rr = r; rr < r + row_sp; rr++) {
					if ((occupied[rr] & mask) != 0) {
						free_ok = 0;
						break;
					}
				}
				if (free_ok) {
					items[i].col = c;
					items[i].col_span = col_sp;
					items[i].row = r;
					items[i].row_span = row_sp;
					items[i].placed = 1;
					for (rr = r; rr < r + row_sp; rr++) {
						occupied[rr] |= mask;
					}
					if (r + row_sp > num_rows) {
						num_rows = r + row_sp;
					}
					found = 1;
				}
			}
		}
		if (!found) {
			items[i].col = 0;
			items[i].col_span = 1;
			items[i].row = num_rows < PGRID_MAX_ROWS ?
					num_rows : PGRID_MAX_ROWS - 1;
			items[i].row_span = 1;
			items[i].placed = 1;
			if (items[i].row + 1 > num_rows) {
				num_rows = items[i].row + 1;
			}
		}
	}

	/* Resolve column track widths (CSS Grid section 11.5 bounded subset). */
	{
		int total_gaps = (num_cols > 1) ? (num_cols - 1) * col_gap : 0;
		int track_avail = inner_w - total_gaps;
		int used_w = 0;
		long total_fr = 0;
		int auto_cols = 0;
		int min_floor[PGRID_MAX_COLS];
		int max_cap[PGRID_MAX_COLS];

		if (track_avail < 0) { track_avail = 0; }
		for (c = 0; c < num_cols; c++) {
			min_floor[c] = 0;
			max_cap[c] = -1;
			tracks[c].width = 0;

			if (tracks[c].min_kind != PGRID_ATOM_NONE) {
				if (tracks[c].min_kind == PGRID_ATOM_AUTO) {
					int imin = 0;
					for (i = 0; i < in_flow_count; i++) {
						if (items[i].col == c && items[i].col_span == 1 &&
								items[i].box->min_width > imin) {
							imin = items[i].box->min_width;
						}
					}
					min_floor[c] = imin;
				} else if (tracks[c].min_kind != PGRID_ATOM_FR) {
					min_floor[c] = pgrid_atom_to_px(tracks[c].min_kind,
							tracks[c].min_val, inner_w, grid,
							unit_ctx);
				}
			}

			if (tracks[c].max_kind == PGRID_ATOM_FR) {
				tracks[c].width = min_floor[c];
				total_fr += tracks[c].max_val > 0 ?
						tracks[c].max_val : 100;
			} else if (tracks[c].max_kind == PGRID_ATOM_AUTO) {
				int imax = min_floor[c];
				for (i = 0; i < in_flow_count; i++) {
					if (items[i].col == c && items[i].col_span == 1 &&
							items[i].box->max_width > imax) {
						imax = items[i].box->max_width;
					}
				}
				tracks[c].width = imax;
				auto_cols++;
			} else {
				int wpx = pgrid_atom_to_px(tracks[c].max_kind,
						tracks[c].max_val, inner_w, grid,
						unit_ctx);
				max_cap[c] = wpx;
				if (wpx < min_floor[c]) { wpx = min_floor[c]; }
				tracks[c].width = wpx;
			}
			used_w += tracks[c].width;
		}

		/* Distribute flexible (fr) tracks respecting minmax() floors. */
		if (total_fr > 0 && track_avail > 0) {
			int fixed_w = 0;
			long rem_fr = total_fr;
			int frozen[PGRID_MAX_COLS];
			int pass;

			for (c = 0; c < num_cols; c++) {
				if (tracks[c].max_kind == PGRID_ATOM_FR) {
					frozen[c] = 0;
				} else {
					frozen[c] = 1;
					fixed_w += tracks[c].width;
				}
			}
			for (pass = 0; pass < num_cols; pass++) {
				int rem_space = track_avail - fixed_w;
				int any_froze = 0;
				if (rem_space < 0) { rem_space = 0; }
				for (c = 0; c < num_cols; c++) {
					if (!frozen[c]) {
						long fv = tracks[c].max_val > 0 ?
								tracks[c].max_val : 100;
						int share = rem_fr > 0 ?
								(int) (((long) rem_space * fv) / rem_fr) : 0;
						if (share < min_floor[c]) {
							tracks[c].width = min_floor[c];
							fixed_w += min_floor[c];
							rem_fr -= fv;
							frozen[c] = 1;
							any_froze = 1;
						}
					}
				}
				if (!any_froze) {
					int rem_px = rem_space;
					for (c = 0; c < num_cols; c++) {
						if (!frozen[c]) {
							long fv = tracks[c].max_val > 0 ?
									tracks[c].max_val : 100;
							int share = rem_fr > 0 ?
									(int) (((long) rem_space * fv) / rem_fr) : 0;
							tracks[c].width = share;
							rem_px -= share;
						}
					}
					/* Give rounding remainder pixels to last fr track. */
					if (rem_px > 0) {
						for (c = num_cols - 1; c >= 0; c--) {
							if (!frozen[c]) {
								tracks[c].width += rem_px;
								break;
							}
						}
					}
					break;
				}
			}
		} else if (auto_cols > 0 && used_w > track_avail && track_avail > 0) {
			/* Clamp oversized auto columns proportionally to container. */
			for (c = 0; c < num_cols; c++) {
				if (tracks[c].max_kind == PGRID_ATOM_AUTO) {
					int scaled = (int) (((long) tracks[c].width *
							(long) track_avail) / (long) used_w);
					if (scaled < min_floor[c]) { scaled = min_floor[c]; }
					tracks[c].width = scaled;
				}
			}
		}

		/* Compute column X offsets relative to grid content left edge. */
		{
			int cx = 0;
			for (c = 0; c < num_cols; c++) {
				col_x[c] = cx;
				cx += tracks[c].width + col_gap;
			}
		}
	}

	/* Lay out each in-flow item within its spanned column track width. */
	memset(row_h, 0, sizeof(row_h));
	for (i = 0; i < in_flow_count; i++) {
		struct box *b = items[i].box;
		int span_w = 0;
		int max_w = -1;
		int min_w = 0;
		int max_h = -1;
		int min_h = 0;
		int content_w;
		int outer_x;

		for (c = items[i].col; c < items[i].col + items[i].col_span; c++) {
			span_w += tracks[c].width;
		}
		if (items[i].col_span > 1) {
			span_w += (items[i].col_span - 1) * col_gap;
		}

		b->width = UNKNOWN_WIDTH;
		b->height = AUTO;
		layout_find_dimensions(unit_ctx, span_w, -1, b, b->style,
				&b->width, &b->height, &max_w, &min_w,
				&max_h, &min_h,
				b->margin, b->padding, b->border);
		items[i].decl_h = b->height;
		items[i].min_h = min_h;
		items[i].max_h = max_h;

		outer_x = lh__non_auto_margin(b, LEFT) +
				lh__non_auto_margin(b, RIGHT) +
				b->border[LEFT].width + b->border[RIGHT].width +
				b->padding[LEFT] + b->padding[RIGHT];
		content_w = span_w - outer_x;
		if (content_w < 0) { content_w = 0; }

		if (b->width == AUTO || b->width == UNKNOWN_WIDTH) {
			b->width = content_w;
		}
		if (max_w >= 0 && b->width > max_w) {
			b->width = max_w;
		}
		if (min_w > 0 && b->width < min_w) {
			b->width = min_w;
		}

		if (b->object != NULL && b->height == AUTO) {
			int iw = content_get_width(b->object);
			int ih = content_get_height(b->object);
			if (iw > 0 && ih > 0) {
				b->height = (int) (((long) b->width * (long) ih) /
						(long) iw);
			}
		} else if (!pgrid_layout_child(b, b->width, content)) {
			free(items);
			return false;
		}

		if (b->height == AUTO) {
			b->height = 0;
		}
		if (max_h >= 0 && b->height > max_h) {
			b->height = max_h;
		}
		if (min_h > 0 && b->height < min_h) {
			b->height = min_h;
		}
		items[i].natural_height = b->height;
		items[i].border_box_height = b->height +
				b->padding[TOP] + b->padding[BOTTOM] +
				b->border[TOP].width + b->border[BOTTOM].width +
				lh__non_auto_margin(b, TOP) +
				lh__non_auto_margin(b, BOTTOM);

		if (items[i].row_span == 1 &&
				items[i].border_box_height > row_h[items[i].row]) {
			row_h[items[i].row] = items[i].border_box_height;
		}
	}

	/* Ensure multi-row spanning items fit inside their spanned rows. */
	for (i = 0; i < in_flow_count; i++) {
		if (items[i].row_span > 1) {
			int span_h = (items[i].row_span - 1) * row_gap;
			int last_r = items[i].row + items[i].row_span - 1;
			for (r = items[i].row; r <= last_r && r < num_rows; r++) {
				span_h += row_h[r];
			}
			if (items[i].border_box_height > span_h && last_r < num_rows) {
				row_h[last_r] += items[i].border_box_height - span_h;
			}
		}
	}

	/* Compute row Y offsets relative to grid content top edge. */
	total_h = 0;
	for (r = 0; r < num_rows; r++) {
		row_y[r] = total_h;
		total_h += row_h[r];
		if (r + 1 < num_rows) {
			total_h += row_gap;
		}
	}

	/* Position every in-flow item (supporting stretch/center/end & margin:auto). */
	for (i = 0; i < in_flow_count; i++) {
		struct box *b = items[i].box;
		int span_w = 0;
		int span_h = 0;
		int extra_x = 0;
		int extra_y = 0;
		int ml = lh__non_auto_margin(b, LEFT);
		int mr = lh__non_auto_margin(b, RIGHT);
		int mt = lh__non_auto_margin(b, TOP);
		int mb = lh__non_auto_margin(b, BOTTOM);
		int outer_w = b->width + b->padding[LEFT] + b->padding[RIGHT] +
				b->border[LEFT].width + b->border[RIGHT].width +
				ml + mr;
		enum css_align_self_e aself = b->style != NULL ?
				css_computed_align_self(b->style) :
				CSS_ALIGN_SELF_AUTO;

		for (c = items[i].col; c < items[i].col + items[i].col_span; c++) {
			span_w += tracks[c].width;
		}
		if (items[i].col_span > 1) {
			span_w += (items[i].col_span - 1) * col_gap;
		}
		for (r = items[i].row; r < items[i].row + items[i].row_span &&
				r < num_rows; r++) {
			span_h += row_h[r];
		}
		if (items[i].row_span > 1) {
			span_h += (items[i].row_span - 1) * row_gap;
		}

		if (span_w > outer_w) {
			if (b->margin[LEFT] == AUTO && b->margin[RIGHT] == AUTO) {
				extra_x = (span_w - outer_w) / 2;
			} else if (b->margin[LEFT] == AUTO) {
				extra_x = span_w - outer_w;
			}
		}

		if (aself == CSS_ALIGN_SELF_AUTO) {
			switch (align_items) {
			case CSS_ALIGN_ITEMS_FLEX_START:
				aself = CSS_ALIGN_SELF_FLEX_START; break;
			case CSS_ALIGN_ITEMS_FLEX_END:
				aself = CSS_ALIGN_SELF_FLEX_END; break;
			case CSS_ALIGN_ITEMS_CENTER:
				aself = CSS_ALIGN_SELF_CENTER; break;
			default:
				aself = CSS_ALIGN_SELF_STRETCH; break;
			}
		}

		if (aself == CSS_ALIGN_SELF_STRETCH &&
				items[i].decl_h == AUTO && b->object == NULL &&
				b->margin[TOP] != AUTO && b->margin[BOTTOM] != AUTO) {
			int target_h = span_h - b->padding[TOP] - b->padding[BOTTOM] -
					b->border[TOP].width - b->border[BOTTOM].width -
					mt - mb;
			if (items[i].max_h >= 0 && target_h > items[i].max_h) {
				target_h = items[i].max_h;
			}
			if (items[i].min_h > 0 && target_h < items[i].min_h) {
				target_h = items[i].min_h;
			}
			if (target_h > b->height) {
				b->height = target_h;
				/* Re-layout nested flex/grid so align-items:flex-end
				 * (e.g. go.dev .Hero-gopher) aligns to stretched height. */
				if (b->type == BOX_FLEX || b->type == BOX_INLINE_FLEX) {
					(void) pgrid_layout_child(b, b->width, content);
					if (b->height < target_h) {
						b->height = target_h;
					}
				}
			}
		} else {
			int item_outer_h = b->height + b->padding[TOP] +
					b->padding[BOTTOM] + b->border[TOP].width +
					b->border[BOTTOM].width + mt + mb;
			int free_y = span_h - item_outer_h;
			if (free_y > 0) {
				if (b->margin[TOP] == AUTO && b->margin[BOTTOM] == AUTO) {
					extra_y = free_y / 2;
				} else if (b->margin[TOP] == AUTO ||
						aself == CSS_ALIGN_SELF_FLEX_END) {
					extra_y = free_y;
				} else if (aself == CSS_ALIGN_SELF_CENTER) {
					extra_y = free_y / 2;
				}
			}
		}

		b->x = grid->padding[LEFT] + col_x[items[i].col] + ml +
				extra_x + b->border[LEFT].width;
		b->y = grid->padding[TOP] + row_y[items[i].row] + mt +
				extra_y + b->border[TOP].width;
	}

	if (grid->height == AUTO) {
		grid->height = total_h;
	}
	if (grid->height != AUTO) {
		if (max_height >= 0 && grid->height > max_height) {
			grid->height = max_height;
		}
		if (min_height > 0 && grid->height < min_height) {
			grid->height = min_height;
		}
	}

	free(items);
	return true;
}

/**
 * Layout a flex container.
 *
 * \param[in] flex             table to layout
 * \param[in] available_width  width of containing block
 * \param[in] content          memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
bool layout_flex(struct box *flex, int available_width,
		html_content *content)
{
	struct flex_ctx *ctx;
	bool success;
	int max_height, min_height;
	success = false;

	if (flex != NULL && flex->style != NULL) {
		enum css_display_e disp = css_computed_display(flex->style,
				false);
		if (disp == CSS_DISPLAY_GRID ||
				disp == CSS_DISPLAY_INLINE_GRID) {
			return layout_grid(flex, available_width, content);
		}
	}

	ctx = layout_flex_ctx__create(content, flex);
	if (ctx == NULL) {
		return false;
	}

	NSLOG(flex, DEEPDEBUG, "box %p: %s, available_width %i, width: %i",
			flex, ctx->horizontal ? "horizontal" : "vertical",
			available_width, flex->width);

	layout_find_dimensions(
			ctx->unit_len_ctx, available_width, -1,
			flex, flex->style, NULL, &flex->height,
			NULL, NULL, &max_height, &min_height,
			flex->margin, flex->padding, flex->border);

	available_width = min(available_width, flex->width);

	if (ctx->horizontal) {
		ctx->available_main = available_width;
		ctx->available_cross = ctx->flex->height;
	} else {
		ctx->available_main = ctx->flex->height;
		ctx->available_cross = available_width;
	}

	NSLOG(flex, DEEPDEBUG, "box %p: available_main: %i",
			flex, ctx->available_main);
	NSLOG(flex, DEEPDEBUG, "box %p: available_cross: %i",
			flex, ctx->available_cross);

	layout_flex_ctx__populate_item_data(ctx, flex, available_width);

	/* Place items onto lines. */
	success = layout_flex__collect_items_into_lines(ctx);
	if (!success) {
		goto cleanup;
	}

	layout_flex__place_lines(ctx);

	if (flex->height == AUTO) {
		flex->height = ctx->horizontal ?
				ctx->cross_size :
				ctx->main_size;
	}

	if (flex->height != AUTO) {
		if (max_height >= 0 && flex->height > max_height) {
			flex->height = max_height;
		}
		if (min_height >  0 && flex->height < min_height) {
			flex->height = min_height;
		}
	}

	success = true;

cleanup:
	layout_flex_ctx__destroy(ctx);

	NSLOG(flex, DEEPDEBUG, "box %p: %s: w: %i, h: %i", flex,
			success ? "success" : "failure",
			flex->width, flex->height);
	return success;
}
