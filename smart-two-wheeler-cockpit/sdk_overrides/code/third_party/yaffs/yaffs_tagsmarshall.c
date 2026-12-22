/*
 * YAFFS: Yet Another Flash File System. A NAND-flash specific file system.
 *
 * Copyright (C) 2002-2018 Aleph One Ltd.
 *
 * Created by Charles Manning <charles@aleph1.co.uk>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This file handles the marshalling (ie internal<-->external structure
 * translation between the internal tags and the stored tags in Yaffs2-style
 * tags storage.
 *
 * Product override note: tag reads are made deterministic at the bridge
 * boundary. A failed NAND read must never leave caller-owned tag fields
 * containing stack garbage; the scanner otherwise mistakes random values
 * for a valid or deleted chunk and can enter allocator/GC recovery loops.
 */

#include "yaffs_guts.h"
#include "yaffs_trace.h"
#include "yaffs_packedtags2.h"

static int yaffs_tags_marshall_write(struct yaffs_dev *dev,
				    int nand_chunk, const u8 *data,
				    const struct yaffs_ext_tags *tags)
{
	struct yaffs_packed_tags2 pt;
	int retval = 0;
	int packed_tags_size =
	    dev->param.no_tags_ecc ? sizeof(pt.t) : sizeof(pt);
	void *packed_tags_ptr =
	    dev->param.no_tags_ecc ? (void *)&pt.t : (void *)&pt;

	yaffs_trace(YAFFS_TRACE_MTD,
		"yaffs_tags_marshall_write chunk %d data %p tags %p",
		nand_chunk, data, tags);

	if (!data || !tags)
		BUG();
	else if (dev->param.inband_tags) {
		struct yaffs_packed_tags2_tags_only *pt2tp;

		pt2tp = (struct yaffs_packed_tags2_tags_only *)(data +
							dev->data_bytes_per_chunk);
		yaffs_pack_tags2_tags_only(dev, pt2tp, tags);
	} else {
		yaffs_pack_tags2(dev, &pt, tags, !dev->param.no_tags_ecc);
	}

	retval = dev->drv.drv_write_chunk_fn(dev, nand_chunk,
			data, dev->param.total_bytes_per_chunk,
			(dev->param.inband_tags) ? NULL : packed_tags_ptr,
			(dev->param.inband_tags) ? 0 : packed_tags_size);

	return (retval == YAFFS_OK) ? YAFFS_OK : YAFFS_FAIL;
}

static int yaffs_tags_marshall_read(struct yaffs_dev *dev,
				   int nand_chunk, u8 *data,
				   struct yaffs_ext_tags *tags)
{
	int retval = YAFFS_FAIL;
	int local_data = 0;
	int tags_only_read;
	u8 spare_buffer[128];
	enum yaffs_ecc_result ecc_result = YAFFS_ECC_RESULT_UNKNOWN;
	struct yaffs_packed_tags2 pt;
	int packed_tags_size;
	void *packed_tags_ptr;

	yaffs_trace(YAFFS_TRACE_MTD,
		"yaffs_tags_marshall_read chunk %d data %p tags %p",
		nand_chunk, data, tags);

	/* Caller-owned tag state is output-only. Clear it before any operation
	 * that can fail so a failed read is always treated as an unusable chunk. */
	if (tags != NULL) {
		memset(tags, 0, sizeof(*tags));
		tags->ecc_result = YAFFS_ECC_RESULT_UNKNOWN;
	}
	if ((dev == NULL) || (dev->drv.drv_read_chunk_fn == NULL)) {
		return YAFFS_FAIL;
	}
	tags_only_read = (data == NULL) && (tags != NULL);

	packed_tags_size =
	    dev->param.no_tags_ecc ? sizeof(pt.t) : sizeof(pt);
	packed_tags_ptr =
	    dev->param.no_tags_ecc ? (void *)&pt.t : (void *)&pt;

	if (dev->param.inband_tags && data == NULL) {
		local_data = 1;
		data = yaffs_get_temp_buffer(dev);
		if (data == NULL) {
			if (tags)
				tags->ecc_result = YAFFS_ECC_RESULT_UNKNOWN;
			return YAFFS_FAIL;
		}
	}

	if (dev->param.inband_tags || (data != NULL && tags == NULL)) {
		retval = dev->drv.drv_read_chunk_fn(dev, nand_chunk,
					data, dev->param.total_bytes_per_chunk,
					NULL, 0,
					&ecc_result);
	} else if (tags != NULL) {
		retval = dev->drv.drv_read_chunk_fn(dev, nand_chunk,
					data, dev->param.total_bytes_per_chunk,
					spare_buffer, packed_tags_size,
					&ecc_result);
	} else {
		BUG();
	}

	if (retval == YAFFS_FAIL ||
	    ecc_result == YAFFS_ECC_RESULT_UNKNOWN) {
		if (local_data)
			yaffs_release_temp_buffer(dev, data);
		if (tags) {
			tags->ecc_result = YAFFS_ECC_RESULT_UNKNOWN;
		}
		return YAFFS_FAIL;
	}

	if (dev->param.inband_tags) {
		if (tags) {
			struct yaffs_packed_tags2_tags_only *pt2tp;

			pt2tp = (struct yaffs_packed_tags2_tags_only *)
				&data[dev->data_bytes_per_chunk];
			yaffs_unpack_tags2_tags_only(dev, tags, pt2tp);
		}
	} else if (tags) {
		memcpy(packed_tags_ptr, spare_buffer, packed_tags_size);
		yaffs_unpack_tags2(dev, tags, &pt, !dev->param.no_tags_ecc);
	}

	/* In-band tags have no separate tags ECC in their packed trailer.
	 * yaffs_unpack_tags2_tags_only() clears the whole extended-tag
	 * structure, including ecc_result, so restore the page ECC result
	 * reported by the NAND bridge before applying the combined policy
	 * below. Without this, every clean in-band page looks like UNKNOWN. */
	if (dev->param.inband_tags && tags != NULL) {
		tags->ecc_result = ecc_result;
	}

	if (local_data)
		yaffs_release_temp_buffer(dev, data);

	if (ecc_result == YAFFS_ECC_RESULT_UNFIXED) {
		if (tags_only_read) {
			tags->chunk_used = 1;
			tags->ecc_result = YAFFS_ECC_RESULT_UNFIXED;
			dev->n_ecc_unfixed++;
			return YAFFS_OK;
		}
		if (tags != NULL) {
			tags->ecc_result = YAFFS_ECC_RESULT_UNFIXED;
			dev->n_ecc_unfixed++;
		}
		return YAFFS_FAIL;
	}

	if (tags) {
		if (ecc_result == YAFFS_ECC_RESULT_FIXED) {
			if (tags->ecc_result <= YAFFS_ECC_RESULT_NO_ERROR)
				tags->ecc_result = YAFFS_ECC_RESULT_FIXED;
			dev->n_ecc_fixed++;
		} else if (ecc_result != YAFFS_ECC_RESULT_NO_ERROR) {
			/* Unknown ECC status cannot be treated as clean flash. */
			tags->ecc_result = YAFFS_ECC_RESULT_UNKNOWN;
			return YAFFS_FAIL;
		}
	}

	return YAFFS_OK;
}

static int yaffs_tags_marshall_query_block(struct yaffs_dev *dev, int block_no,
			       enum yaffs_block_state *state,
			       u32 *seq_number)
{
	struct yaffs_ext_tags t = {0};
	int retval;
	int read_result;

	yaffs_trace(YAFFS_TRACE_MTD, "yaffs_tags_marshall_query_block %d",
			block_no);

	*state = YAFFS_BLOCK_STATE_UNKNOWN;
	*seq_number = 0;

	if ((dev == NULL) || (dev->drv.drv_check_bad_fn == NULL) ||
	    (dev->drv.drv_read_chunk_fn == NULL)) {
		return YAFFS_FAIL;
	}

	retval = dev->drv.drv_check_bad_fn(dev, block_no);
	if (retval == YAFFS_FAIL) {
		yaffs_trace(YAFFS_TRACE_MTD, "block is bad");
		*state = YAFFS_BLOCK_STATE_DEAD;
		*seq_number = 0;
	} else {
		read_result = yaffs_tags_marshall_read(dev,
				block_no * dev->param.chunks_per_block,
				NULL, &t);
		if (read_result == YAFFS_OK && t.chunk_used) {
			*seq_number = t.seq_number;
			*state = YAFFS_BLOCK_STATE_NEEDS_SCAN;
		} else if (read_result == YAFFS_OK) {
			*seq_number = 0;
			*state = YAFFS_BLOCK_STATE_EMPTY;
		} else {
			/* A failed tag read is not evidence that the block is
			 * erased. Fail the query so the caller aborts mount; treating
			 * this as EMPTY would let /data allocate over live data. */
			yaffs_trace(YAFFS_TRACE_MTD,
				"block %d tag read failed ecc_result=%d",
				block_no, (int)t.ecc_result);
			*state = YAFFS_BLOCK_STATE_UNKNOWN;
			*seq_number = 0;
			retval = YAFFS_FAIL;
		}
	}

	yaffs_trace(YAFFS_TRACE_MTD,
		"block query returns  seq %d state %d",
		*seq_number, *state);

	return (retval == YAFFS_OK) ? YAFFS_OK : YAFFS_FAIL;
}

static int yaffs_tags_marshall_mark_bad(struct yaffs_dev *dev, int block_no)
{
	return dev->drv.drv_mark_bad_fn(dev, block_no);
}

void yaffs_tags_marshall_install(struct yaffs_dev *dev)
{
	if (!dev->param.is_yaffs2)
		return;

	if (!dev->tagger.write_chunk_tags_fn)
		dev->tagger.write_chunk_tags_fn = yaffs_tags_marshall_write;

	if (!dev->tagger.read_chunk_tags_fn)
		dev->tagger.read_chunk_tags_fn = yaffs_tags_marshall_read;

	if (!dev->tagger.query_block_fn)
		dev->tagger.query_block_fn = yaffs_tags_marshall_query_block;

	if (!dev->tagger.mark_bad_fn)
		dev->tagger.mark_bad_fn = yaffs_tags_marshall_mark_bad;
}
