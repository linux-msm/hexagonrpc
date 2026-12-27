// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Tests for the FastRPC listener's request validation.
 *
 * run_fastrpc_listener() only talks to the DSP through
 * adsp_listener_init2()/adsp_listener_next2(), so a stub hexagonrpc() can
 * feed it crafted requests without a device.  The cases cover the malformed
 * scalar signatures from issue #33: a signature that announces zero input
 * buffers or omits the primitive output buffer slot has to be rejected
 * before count_sizes4()/alloc_outbufs4() index past the decoded buffers.
 *
 * Note: the zero-input-buffer case is an out-of-bounds read of a malloc(0)
 * region, which happens to fail validation on most allocators even without
 * the fix.  Build with -Db_sanitize=address (or run under valgrind) to see
 * it fail before the fix; the short-output-buffer cases fail either way.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libhexagonrpc/error.h>
#include <libhexagonrpc/hexagonrpc.h>

#include "../hexagonrpcd/interface/adsp_listener.h"
#include "../hexagonrpcd/interface/apps_std.h"
#include "../hexagonrpcd/iobuffer.h"
#include "../hexagonrpcd/listener.h"

struct request {
	uint32_t sc;
	uint32_t handle;
	size_t inbufs_len;
	unsigned char *inbufs;
};

static struct request g_requests[1];
static size_t g_n_requests;
static size_t g_next_request;
static bool g_terminal_sent;
static int g_init_calls;
static int g_impl_calls;
static uint32_t g_last_result;

static void put_u32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char) (v & 0xff);
	p[1] = (unsigned char) ((v >> 8) & 0xff);
	p[2] = (unsigned char) ((v >> 16) & 0xff);
	p[3] = (unsigned char) ((v >> 24) & 0xff);
}

/*
 * Stub transport.  The listener calls adsp_listener_init2() once and then
 * adsp_listener_next2() for every iteration, passing the reply of the
 * previous request and receiving the next one.
 */
int hexagonrpc(const struct hrpc_method_def_interp4 *def,
	       int fd, uint32_t handle, ...)
{
	va_list ap;
	uint32_t *rctx_out, *handle_out, *sc_out, *inbufs_len_out;
	uint32_t inbufs_size;
	char *inbufs;

	(void) fd;
	(void) handle;

	va_start(ap, handle);

	if (def == &adsp_listener_init2_def) {
		va_end(ap);
		g_init_calls++;
		return 0;
	}

	if (def != &adsp_listener_next2_def) {
		va_end(ap);
		fprintf(stderr, "stub: unexpected method definition\n");
		return -1;
	}

	(void) va_arg(ap, uint32_t); /* rctx */
	g_last_result = va_arg(ap, uint32_t);
	(void) va_arg(ap, uint32_t); /* outbufs_len */
	(void) va_arg(ap, const void *); /* outbufs */
	rctx_out = va_arg(ap, uint32_t *);
	handle_out = va_arg(ap, uint32_t *);
	sc_out = va_arg(ap, uint32_t *);
	inbufs_len_out = va_arg(ap, uint32_t *);
	inbufs_size = va_arg(ap, uint32_t);
	inbufs = va_arg(ap, char *);
	va_end(ap);

	if (g_next_request < g_n_requests) {
		const struct request *rq = &g_requests[g_next_request++];

		*rctx_out = 0x1000;
		*handle_out = rq->handle;
		*sc_out = rq->sc;
		if (rq->inbufs_len)
			memcpy(inbufs, rq->inbufs, rq->inbufs_len);
		*inbufs_len_out = (uint32_t) rq->inbufs_len;
		return 0;
	}

	if (!g_terminal_sent) {
		/* Announce more input than the listener's buffer holds. */
		g_terminal_sent = true;
		*rctx_out = 0x1001;
		*handle_out = 0;
		*sc_out = REMOTE_SCALARS_MAKE(0, 0, 0);
		*inbufs_len_out = inbufs_size + 1;
		return 0;
	}

	return 1;
}

/* Test interface: positions match the apps_std method ids. */
static uint32_t stub_impl(void *data, const struct fastrpc_io_buffer *inbufs,
			  struct fastrpc_io_buffer *outbufs)
{
	(void) data;
	(void) inbufs;
	(void) outbufs;
	g_impl_calls++;
	return AEE_SUCCESS;
}

static const struct fastrpc_function_impl test_procs[27] = {
	[4] = { .def = &apps_std_fread_def, .impl = stub_impl },
	[26] = { .def = &apps_std_opendir_def, .impl = stub_impl },
};

static const struct fastrpc_interface test_iface = {
	.name = "test",
	.data = NULL,
	.n_procs = HRPC_ARRAY_SIZE(test_procs),
	.procs = test_procs,
};

static struct fastrpc_interface *test_ifaces[1] = {
	(struct fastrpc_interface *) &test_iface,
};

/*
 * Send one request through run_fastrpc_listener() and return the listener's
 * return code, filling *impl_calls with the number of procedure calls.
 */
static int run_request(uint32_t sc, size_t n_in, const size_t *sizes,
		       const void *const *datas, int *impl_calls)
{
	struct fastrpc_io_buffer bufs[4];
	struct request *rq = &g_requests[0];
	size_t i;
	int ret;

	for (i = 0; i < n_in; i++) {
		bufs[i].s = sizes[i];
		bufs[i].p = (void *) datas[i];
	}

	rq->sc = sc;
	rq->handle = 0;
	rq->inbufs_len = outbufs_calculate_size(n_in, bufs);
	rq->inbufs = NULL;
	if (rq->inbufs_len) {
		rq->inbufs = malloc(rq->inbufs_len);
		if (rq->inbufs == NULL) {
			fprintf(stderr, "out of memory\n");
			exit(2);
		}
		outbufs_encode(n_in, bufs, rq->inbufs);
	}

	g_n_requests = 1;
	g_next_request = 0;
	g_terminal_sent = false;
	g_init_calls = 0;
	g_impl_calls = 0;
	g_last_result = 0xffffffff;

	ret = run_fastrpc_listener(-1, 1, test_ifaces);

	*impl_calls = g_impl_calls;
	free(rq->inbufs);
	rq->inbufs = NULL;

	if (g_init_calls != 1) {
		fprintf(stderr, "init_calls=%d, want 1\n", g_init_calls);
		return -2;
	}

	return ret;
}

static int fails;

static void expect(int condition, const char *name, const char *what)
{
	if (condition)
		return;
	fprintf(stderr, "FAIL %s: %s\n", name, what);
	fails++;
}

/* fread with n_in=0: count_sizes4() must not read inbufs[0]. */
static int test_zero_inbufs(void)
{
	const char *name = "zero_inbufs_fread";
	int calls, ret;

	ret = run_request(REMOTE_SCALARS_MAKE(4, 0, 2), 0, NULL, NULL, &calls);
	expect(calls == 0, name, "method was invoked");
	expect(ret == 1, name, "listener did not stop on the invalid request");
	printf("%s: ret=%d impl_calls=%d\n", name, ret, calls);
	return 0;
}

/* fread with n_out=1: the primitive output buffer slot is missing. */
static int test_short_outbufs(void)
{
	const char *name = "short_outbufs_fread";
	unsigned char prim[8];
	const size_t sizes[1] = { sizeof(prim) };
	const void *datas[1] = { prim };
	int calls, ret;

	put_u32(prim, 5); /* fd */
	put_u32(prim + 4, 4); /* size */

	ret = run_request(REMOTE_SCALARS_MAKE(4, 1, 1), 1, sizes, datas,
			  &calls);
	expect(calls == 0, name, "method was invoked");
	expect(ret == 1, name, "listener did not stop on the invalid request");
	printf("%s: ret=%d impl_calls=%d\n", name, ret, calls);
	return 0;
}

/* opendir with n_out=0: same missing slot, no OUT_BLOB_SEQ in the def. */
static int test_missing_prim_outbuf_opendir(void)
{
	const char *name = "missing_prim_outbuf_opendir";
	unsigned char prim[4];
	const unsigned char path[1] = { '/' };
	const size_t sizes[2] = { sizeof(prim), sizeof(path) };
	const void *datas[2] = { prim, path };
	int calls, ret;

	put_u32(prim, 1); /* BLOB_SEQ length */

	ret = run_request(REMOTE_SCALARS_MAKE(26, 2, 0), 2, sizes, datas,
			  &calls);
	expect(calls == 0, name, "method was invoked");
	expect(ret == 1, name, "listener did not stop on the invalid request");
	printf("%s: ret=%d impl_calls=%d\n", name, ret, calls);
	return 0;
}

/* Valid fread: accepted, method runs, listener keeps serving. */
static int test_valid_fread(void)
{
	const char *name = "valid_fread";
	unsigned char prim[8];
	const size_t sizes[1] = { sizeof(prim) };
	const void *datas[1] = { prim };
	int calls, ret;

	put_u32(prim, 5);
	put_u32(prim + 4, 4);

	ret = run_request(REMOTE_SCALARS_MAKE(4, 1, 2), 1, sizes, datas,
			  &calls);
	expect(calls == 1, name, "method was not invoked exactly once");
	expect(ret == -1, name, "listener did not reach the end of the script");
	expect(g_last_result == AEE_SUCCESS, name, "result is not AEE_SUCCESS");
	printf("%s: ret=%d impl_calls=%d result=%#x\n", name, ret, calls,
	       g_last_result);
	return 0;
}

/* One extra outbuf is still tolerated (existing behaviour). */
static int test_extra_outbuf(void)
{
	const char *name = "extra_outbuf_tolerated";
	unsigned char prim[8];
	const size_t sizes[1] = { sizeof(prim) };
	const void *datas[1] = { prim };
	int calls, ret;

	put_u32(prim, 5);
	put_u32(prim + 4, 4);

	ret = run_request(REMOTE_SCALARS_MAKE(4, 1, 3), 1, sizes, datas,
			  &calls);
	expect(calls == 1, name, "method was not invoked exactly once");
	expect(ret == -1, name, "listener did not reach the end of the script");
	expect(g_last_result == AEE_SUCCESS, name, "result is not AEE_SUCCESS");
	printf("%s: ret=%d impl_calls=%d result=%#x\n", name, ret, calls,
	       g_last_result);
	return 0;
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);

	test_zero_inbufs();
	test_short_outbufs();
	test_missing_prim_outbuf_opendir();
	test_valid_fread();
	test_extra_outbuf();

	if (fails)
		fprintf(stderr, "FAILS=%d\n", fails);
	else
		printf("LISTENER_TEST_OK\n");

	return fails ? 1 : 0;
}
