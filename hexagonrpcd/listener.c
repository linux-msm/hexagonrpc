/*
 * FastRPC reverse tunnel
 *
 * Copyright (C) 2023 The Sensor Shell Contributors
 *
 * This file is part of sensh.
 *
 * Sensh is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <inttypes.h>
#include <libhexagonrpc/error.h>
#include <libhexagonrpc/hexagonrpc.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>

#include "interface/adsp_listener.h"
#include "iobuffer.h"
#include "listener.h"

#define HRPC_INBUFS_MAX (512 * 1024)

static int count_sizes_in_type4(const struct hrpc_inner_type_def_interp4 *type,
				const struct fastrpc_io_buffer **curr_inbuf,
				const struct fastrpc_io_buffer *inbufs_end,
				const void **inst, const void *end)
{
	size_t size, i;

	for (i = 0; i < type->s; i++) {
		switch (type->p[i].t) {
			case HRPC_ARG_BLOB:
				*inst = (const char *) *inst + type->p[i].d;
				if (*inst > end)
					return -1;

				break;
			case HRPC_ARG_BLOB_SEQ:
				if ((const void *) ((const uint32_t *) *inst + 1) > end)
					return -1;

				if (*curr_inbuf >= inbufs_end)
					return -1;

				size = *(const uint32_t *) *inst;
				size *= type->p[i].d;
				if ((*curr_inbuf)->s != size)
					return -1;

				*inst = (const uint32_t *) *inst + 1;
				(*curr_inbuf)++;
				break;
			default:
				return -1;
		}
	}

	return 0;
}

static int count_sizes_out_type4(const struct hrpc_inner_type_def_interp4 *type,
				 uint8_t *n_outbufs,
				 const void **inst, const void *end)
{
	size_t i;

	for (i = 0; i < type->s; i++) {
		switch (type->p[i].t) {
			case HRPC_ARG_BLOB:
				break;
			case HRPC_ARG_BLOB_SEQ:
				*inst = (const uint32_t *) *inst + 1;
				if (*inst > end)
					return -1;

				if (*n_outbufs == 0)
					return -1;
				(*n_outbufs)--;
				break;
			default:
				return -1;
		}
	}

	return 0;
}

static int count_sizes4(const struct hrpc_method_def_interp4 *def,
			uint8_t n_inbufs, uint8_t n_outbufs,
			const struct fastrpc_io_buffer *inbufs)
{
	const struct hrpc_inner_type_def_interp4 *inner_type;
	const void *pos = inbufs[0].p;
	const void *end = (const char *) inbufs[0].p + inbufs[0].s;
	const struct fastrpc_io_buffer *inbufs_end = &inbufs[n_inbufs];
	const struct fastrpc_io_buffer *curr_inbuf = &inbufs[1];
	size_t size, i, j;
	const void *inner_pos;
	const void *inner_end;
	int ret;

	if (def->msg_id > 30)
		pos = (const uint32_t *) pos + 1;

	for (i = 0; i < def->n_args; i++) {
		switch (def->args[i].t) {
			case HRPC_ARG_WORD:
				if (def->args[i].d != 4 && def->args[i].d != 8)
					return -1;

				/* fall through */
			case HRPC_ARG_BLOB:
				pos = (const char *) pos + def->args[i].d;
				if (pos > end)
					return -1;

				break;
			case HRPC_ARG_TYPE:
				inner_type = &def->inner_types[def->args[i].d];
				ret = count_sizes_in_type4(inner_type,
							   &curr_inbuf,
							   inbufs_end,
							   &pos, end);
				if (ret)
					return -1;

				break;
			case HRPC_ARG_BLOB_SEQ:
				if ((const void *) ((const uint32_t *) pos + 1) > end)
					return -1;

				if (curr_inbuf >= inbufs_end)
					return -1;

				size = *(const uint32_t *) pos * def->args[i].d;
				if (curr_inbuf->s != size)
					return -1;

				pos = (const uint32_t *) pos + 1;
				curr_inbuf++;
				break;
			case HRPC_ARG_TYPE_SEQ:
				if ((const void *) ((const uint32_t *) pos + 1) > end)
					return -1;

				if (curr_inbuf >= inbufs_end)
					return -1;

				size = *(const uint32_t *) pos;
				pos = (const uint32_t *) pos + 1;

				inner_type = &def->inner_types[def->args[i].d];
				inner_pos = curr_inbuf->p;
				inner_end = (const char *) curr_inbuf->p + curr_inbuf->s;
				curr_inbuf++;
				for (j = 0; j < size; j++) {
					ret = count_sizes_in_type4(inner_type,
								   &curr_inbuf,
								   inbufs_end,
								   &inner_pos,
								   inner_end);
					if (ret)
						return -1;
				}

				break;
			case HRPC_ARG_OUT_BLOB:
				break;
			case HRPC_ARG_OUT_TYPE:
				inner_type = &def->inner_types[def->args[i].d];
				ret = count_sizes_out_type4(inner_type,
							    &n_outbufs,
							    &pos, end);
				if (ret)
					return -1;

				break;
			case HRPC_ARG_OUT_BLOB_SEQ:
				if ((const void *) ((const uint32_t *) pos + 1) > end)
					return -1;

				if (n_outbufs == 0)
					return -1;

				pos = (const uint32_t *) pos + 1;
				n_outbufs--;
				break;
			case HRPC_ARG_OUT_TYPE_SEQ:
				if ((const void *) ((const uint32_t *) pos + 1) > end)
					return -1;

				if (curr_inbuf >= inbufs_end)
					return -1;

				size = *(const uint32_t *) pos;
				pos = (const uint32_t *) pos + 1;

				inner_type = &def->inner_types[def->args[i].d];
				inner_pos = curr_inbuf->p;
				inner_end = (const char *) curr_inbuf->p + curr_inbuf->s;
				curr_inbuf++;
				for (j = 0; j < size; j++) {
					ret = count_sizes_out_type4(inner_type,
								    &n_outbufs,
								    &inner_pos,
								    inner_end);
					if (ret)
						return -1;
				}

				break;
			default:
				return -1;
		}
	}

	return 0;
}

static int alloc_outbufs_in_type4(const struct hrpc_inner_type_def_interp4 *type,
				  const struct fastrpc_io_buffer **curr_inbuf,
				  const void **inst)
{
	size_t i;

	for (i = 0; i < type->s; i++) {
		switch (type->p[i].t) {
			case HRPC_ARG_BLOB:
				*inst = (const char *) *inst + type->p[i].d;
				break;
			case HRPC_ARG_BLOB_SEQ:
				*inst = (const uint32_t *) *inst + 1;
				(*curr_inbuf)++;
				break;
			default:
				return -1;
		}
	}

	return 0;
}

static int alloc_outbufs_out_type4(const struct hrpc_inner_type_def_interp4 *type,
				   struct fastrpc_io_buffer **curr_outbuf,
				   const void **inst_in, size_t *n_inst_out)
{
	size_t size, i;

	for (i = 0; i < type->s; i++) {
		switch (type->p[i].t) {
			case HRPC_ARG_BLOB:
				*n_inst_out += type->p[i].d;
				break;
			case HRPC_ARG_BLOB_SEQ:
				size = type->p[i].d;
				size *= *(const uint32_t *) *inst_in;

				(*curr_outbuf)->s = size;
				(*curr_outbuf)->p = malloc(size);
				if ((*curr_outbuf)->p == NULL)
					return -1;

				*inst_in = (const uint32_t *) *inst_in + 1;
				(*curr_outbuf)++;
				break;
			default:
				return -1;
		}
	}

	return 0;
}

static struct fastrpc_io_buffer *alloc_outbufs4(const struct hrpc_method_def_interp4 *def,
						const struct fastrpc_io_buffer *inbufs,
						uint8_t n_outbufs)
{
	const struct hrpc_inner_type_def_interp4 *inner_type;
	const void *prim_in = inbufs[0].p;
	struct fastrpc_io_buffer *out, *curr_outbuf, *inner_outbuf;
	const struct fastrpc_io_buffer *curr_inbuf = &inbufs[1];
	const void *inner_pos;
	size_t i, j, size, prim_out_size = 0;
	int ret;

	curr_outbuf = out = calloc(n_outbufs, sizeof(*out));
	if (out == NULL)
		return NULL;

	for (i = 0; i < def->n_args; i++) {
		if (def->args[i].t == HRPC_ARG_OUT_BLOB
		 || def->args[i].t == HRPC_ARG_OUT_TYPE) {
			curr_outbuf = &out[1];
			break;
		}
	}

	for (i = 0; i < def->n_args; i++) {
		switch (def->args[i].t) {
			case HRPC_ARG_WORD:
			case HRPC_ARG_BLOB:
				prim_in = (const char *) prim_in + def->args[i].d;
				break;
			case HRPC_ARG_TYPE:
				inner_type = &def->inner_types[def->args[i].d];
				ret = alloc_outbufs_in_type4(inner_type,
							     &curr_inbuf,
							     &prim_in);
				if (ret)
					return NULL;

				break;
			case HRPC_ARG_BLOB_SEQ:
				prim_in = (const uint32_t *) prim_in + 1;
				curr_inbuf++;
				break;
			case HRPC_ARG_TYPE_SEQ:
				size = *(const uint32_t *) prim_in;
				prim_in = (const uint32_t *) prim_in + 1;

				inner_type = &def->inner_types[def->args[i].d];
				inner_pos = curr_inbuf->p;
				curr_inbuf++;
				for (j = 0; j < size; j++) {
					ret = alloc_outbufs_in_type4(inner_type,
								     &curr_inbuf,
								     &inner_pos);
					if (ret)
						return NULL;
				}

				break;
			case HRPC_ARG_OUT_BLOB:
				prim_out_size += def->args[i].d;
				break;
			case HRPC_ARG_OUT_TYPE:
				inner_type = &def->inner_types[def->args[i].d];
				ret = alloc_outbufs_out_type4(inner_type,
							      &curr_outbuf,
							      &prim_in,
							      &prim_out_size);
				if (ret)
					return NULL;

				break;
			case HRPC_ARG_OUT_BLOB_SEQ:
				size = *(const uint32_t *) prim_in;
				size *= def->args[i].d;

				curr_outbuf->s = size;
				curr_outbuf->p = malloc(size);
				if (curr_outbuf->p == NULL)
					goto err;

				curr_outbuf++;

				prim_in = (const uint32_t *) prim_in + 1;
				break;
			case HRPC_ARG_OUT_TYPE_SEQ:
				size = *(const uint32_t *) prim_in;
				prim_in = (const uint32_t *) prim_in + 1;

				inner_type = &def->inner_types[def->args[i].d];
				inner_pos = curr_inbuf->p;
				curr_inbuf++;

				inner_outbuf = curr_outbuf;
				curr_outbuf++;

				for (j = 0; j < size; j++) {
					ret = alloc_outbufs_out_type4(inner_type,
								      &curr_outbuf,
								      &inner_pos,
								      &inner_outbuf->s);
					if (ret)
						return NULL;
				}

				inner_outbuf->p = malloc(inner_outbuf->s);
				if (inner_outbuf->p == NULL)
					return NULL;

				break;
			default:
				goto err;
		}
	}

	if (prim_out_size != 0) {
		out[0].s = prim_out_size;
		out[0].p = malloc(prim_out_size);
		if (out[0].p == NULL)
			goto err;
	}

	return out;

err:
	for (; curr_outbuf >= out; curr_outbuf--) {
		if (curr_outbuf->p != NULL)
			free(curr_outbuf->p);
	}

	free(out);

	return NULL;
}

static int return_for_next_invoke(int fd,
				  uint32_t result,
				  uint32_t *rctx,
				  uint32_t *handle,
				  uint32_t *sc,
				  const struct fastrpc_io_buffer *returned,
				  struct fastrpc_io_buffer **decoded,
				  char *inbufs)
{
	struct fastrpc_decoder_context *ctx;
	char *outbufs = NULL;
	uint32_t inbufs_len;
	uint32_t outbufs_len;
	int ret;

	outbufs_len = outbufs_calculate_size(REMOTE_SCALARS_OUTBUFS(*sc), returned);

	if (outbufs_len) {
		outbufs = malloc(outbufs_len);
		if (outbufs == NULL) {
			perror("Could not allocate encoded output buffer");
			return -1;
		}

		outbufs_encode(REMOTE_SCALARS_OUTBUFS(*sc), returned, outbufs);
	}

	ret = adsp_listener_next2(fd,
				  *rctx, result,
				  outbufs_len, outbufs,
				  rctx, handle, sc,
				  &inbufs_len, HRPC_INBUFS_MAX, inbufs);
	if (ret) {
		if (ret == -1)
			perror("Could not fetch next FastRPC message");
		else
			fprintf(stderr, "Could not fetch next FastRPC message: %d\n", ret);

		goto err_free_outbufs;
	}

	if (inbufs_len > HRPC_INBUFS_MAX) {
		fprintf(stderr, "Input buffers larger than %d are not supported\n",
				HRPC_INBUFS_MAX);
		ret = -1;
		goto err_free_outbufs;
	}

	ctx = inbuf_decode_start(*sc);
	if (!ctx) {
		perror("Could not start decoding");
		ret = -1;
		goto err_free_outbufs;
	}

	ret = inbuf_decode(ctx, inbufs_len, inbufs);
	if (ret) {
		perror("Could not decode");
		goto err_free_outbufs;
	}

	if (!inbuf_decode_is_complete(ctx)) {
		fprintf(stderr, "Expected more input buffers\n");
		ret = -1;
		goto err_free_outbufs;
	}

	*decoded = inbuf_decode_finish(ctx);

err_free_outbufs:
	free(outbufs);
	return ret;
}

/*
 * Build an output buffer array for an error reply.  The DSP still expects
 * every output buffer the scalar signature announced, sized like the method
 * definition says where we know it (OUT_BLOB), and as an empty buffer where
 * the size depends on input data we could not trust.  This keeps the reply
 * well-formed without writing past the buffer the DSP provided.
 */
static struct fastrpc_io_buffer *alloc_error_outbufs(const struct hrpc_method_def_interp4 *def,
						     uint8_t n_outbufs)
{
	struct fastrpc_io_buffer *out;
	size_t i, prim_size = 0;
	bool has_prim = false;

	out = calloc(n_outbufs ? n_outbufs : 1, sizeof(*out));
	if (out == NULL)
		return NULL;

	if (def == NULL || n_outbufs == 0)
		return out;

	for (i = 0; i < def->n_args; i++) {
		switch (def->args[i].t) {
			case HRPC_ARG_OUT_BLOB:
				has_prim = true;
				prim_size += def->args[i].d;
				break;
			case HRPC_ARG_OUT_TYPE:
				has_prim = true;
				break;
			default:
				break;
		}
	}

	/*
	 * out[0] is the primitive output buffer: all OUT_BLOB arguments are
	 * packed into it.  Remaining output buffers (OUT_BLOB_SEQ and friends)
	 * have sizes derived from input we could not validate, so leave them
	 * empty rather than guessing.
	 */
	if (has_prim) {
		out[0].s = prim_size;
		if (prim_size != 0) {
			out[0].p = calloc(1, prim_size);
			if (out[0].p == NULL) {
				free(out);
				return NULL;
			}
		}
	}

	return out;
}

/*
 * Reply with an error result and keep the listener alive.  Returning non-zero
 * here means we could not even build a well-formed reply, which is fatal.
 */
static int reply_error(uint32_t method,
		       const struct hrpc_method_def_interp4 *def,
		       uint8_t n_out,
		       uint32_t *result, uint32_t code,
		       struct fastrpc_io_buffer **returned)
{
	*returned = alloc_error_outbufs(def, n_out);
	if (*returned == NULL) {
		fprintf(stderr, "method %u: could not allocate error output buffers\n",
				method);
		*result = AEE_ENOMEMORY;
		return 1;
	}

	*result = code;

	return 0;
}

static int invoke_requested_procedure(size_t n_ifaces,
				      struct fastrpc_interface **ifaces,
				      uint32_t handle,
				      uint32_t sc,
			              uint32_t *result,
				      const struct fastrpc_io_buffer *decoded,
				      struct fastrpc_io_buffer **returned)
{
	const struct hrpc_method_def_interp4 *def;
	const struct fastrpc_function_impl *impl;
	uint8_t n_out = REMOTE_SCALARS_OUTBUFS(sc);
	uint32_t method, sc_method = REMOTE_SCALARS_METHOD(sc);
	int ret;

	method = sc_method;
	if (sc_method >= 31) {
		if (REMOTE_SCALARS_INBUFS(sc) == 0
		 || decoded[0].s < sizeof(uint32_t)) {
			fprintf(stderr, "method %u: expected extended method ID, but got none\n",
					sc_method);
			return reply_error(sc_method, NULL, n_out, result,
					   AEE_EBADPARM, returned);
		}

		method = *(const uint32_t *) decoded[0].p;
	}

	if (sc & 0xff) {
		fprintf(stderr, "method %u: handles are not supported, but got %u in, %u out\n",
				method, (sc & 0xf0) >> 4, sc & 0xf);
		return reply_error(method, NULL, n_out, result, AEE_EBADPARM,
				   returned);
	}

	if (handle >= n_ifaces) {
		fprintf(stderr, "method %u: unsupported handle: %u\n", method, handle);
		return reply_error(method, NULL, n_out, result, AEE_EUNSUPPORTED,
				   returned);
	}

	if (method >= ifaces[handle]->n_procs) {
		fprintf(stderr, "method %u: unsupported method (%08x)\n", method, sc);
		return reply_error(method, NULL, n_out, result, AEE_EUNSUPPORTED,
				   returned);
	}

	impl = &ifaces[handle]->procs[method];

	if (impl->def == NULL || impl->impl == NULL) {
		fprintf(stderr, "method %u: unsupported method (%08x)\n", method, sc);
		return reply_error(method, NULL, n_out, result, AEE_EUNSUPPORTED,
				   returned);
	}

	def = impl->def;

	ret = count_sizes4(def, REMOTE_SCALARS_INBUFS(sc), n_out, decoded);
	if (ret) {
		/*
		 * The signature we have does not match what the DSP sent.  Reply
		 * with an error but keep serving: aborting here would tear down
		 * the whole listener and leave the DSP half-attached.
		 */
		fprintf(stderr, "method %u: invoked with %u/%u buffers, signature mismatch\n",
				method, REMOTE_SCALARS_INBUFS(sc), n_out);
		return reply_error(method, def, n_out, result, AEE_EBADPARM,
				   returned);
	}

	*returned = alloc_outbufs4(def, decoded, n_out);
	if (*returned == NULL && n_out > 0) {
		fprintf(stderr, "method %u: could not allocate output buffers\n",
				method);
		return reply_error(method, def, n_out, result, AEE_ENOMEMORY,
				   returned);
	}

	*result = impl->impl(ifaces[handle]->data, decoded, *returned);

	return 0;
}

int run_fastrpc_listener(int fd,
			 size_t n_ifaces,
			 struct fastrpc_interface **ifaces)
{
	struct fastrpc_io_buffer *decoded = NULL,
				 *returned = NULL;
	uint32_t result = 0xffffffff;
	uint32_t handle;
	uint32_t rctx = 0;
	uint32_t sc = REMOTE_SCALARS_MAKE(0, 0, 0);
	uint32_t n_outbufs = 0;
	char *inbufs;
	int ret;

	ret = adsp_listener_init2(fd);
	if (ret) {
		fprintf(stderr, "Could not initialize the listener: %u\n", ret);
		return ret;
	}

	/* Reused for every incoming message instead of reallocating 512 KiB. */
	inbufs = malloc(HRPC_INBUFS_MAX);
	if (inbufs == NULL) {
		perror("Could not allocate encoded input buffer");
		return -1;
	}

	while (!ret) {
		ret = return_for_next_invoke(fd,
					     result, &rctx, &handle, &sc,
					     returned, &decoded, inbufs);
		if (ret)
			break;

		if (returned != NULL)
			iobuf_free(n_outbufs, returned);

		ret = invoke_requested_procedure(n_ifaces, ifaces,
						 handle, sc, &result,
						 decoded, &returned);
		if (ret)
			break;

		if (decoded != NULL)
			iobuf_free(REMOTE_SCALARS_INBUFS(sc), decoded);

		n_outbufs = REMOTE_SCALARS_OUTBUFS(sc);
	}

	free(inbufs);

	return ret;
}
