#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <stdint.h>
#include <process.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <threads.h>
#endif
//#include <stdatomic.h>

#include <mongoose.h>
#include "q_shared.h"
#include "qcommon.h"

#ifdef _WIN32
typedef CRITICAL_SECTION net_mtx_t;

typedef struct {
	HANDLE event;
} net_cnd_t;

typedef struct {
	HANDLE handle;
	int (*func)(void *);
	void *arg;
} net_thrd_t;

static void net_mtx_init(net_mtx_t *mutex) {
	InitializeCriticalSection(mutex);
}

static void net_mtx_destroy(net_mtx_t *mutex) {
	DeleteCriticalSection(mutex);
}

static void net_mtx_lock(net_mtx_t *mutex) {
	EnterCriticalSection(mutex);
}

static void net_mtx_unlock(net_mtx_t *mutex) {
	LeaveCriticalSection(mutex);
}

static void net_cnd_init(net_cnd_t *cond) {
	cond->event = CreateEvent(NULL, FALSE, FALSE, NULL);
}

static void net_cnd_destroy(net_cnd_t *cond) {
	if (cond->event) {
		CloseHandle(cond->event);
		cond->event = NULL;
	}
}

static void net_cnd_signal(net_cnd_t *cond) {
	if (cond->event) {
		SetEvent(cond->event);
	}
}

static void net_cnd_broadcast(net_cnd_t *cond) {
	if (cond->event) {
		SetEvent(cond->event);
	}
}

static void net_cnd_wait(net_cnd_t *cond, net_mtx_t *mutex) {
	LeaveCriticalSection(mutex);
	if (cond->event) {
		WaitForSingleObject(cond->event, INFINITE);
	}
	EnterCriticalSection(mutex);
}

static unsigned __stdcall net_thrd_entry(void *arg) {
	net_thrd_t *thread = (net_thrd_t *)arg;

	thread->func(thread->arg);
	return 0;
}

static qboolean net_thrd_create(net_thrd_t *thread, int (*func)(void *), void *arg) {
	uintptr_t handle;

	thread->func = func;
	thread->arg = arg;
	handle = _beginthreadex(NULL, 0, net_thrd_entry, thread, 0, NULL);
	thread->handle = (HANDLE)handle;
	return (thread->handle != NULL) ? qtrue : qfalse;
}

static void net_thrd_join(net_thrd_t *thread, int *result) {
	(void)result;
	if (thread->handle) {
		WaitForSingleObject(thread->handle, INFINITE);
		CloseHandle(thread->handle);
		thread->handle = NULL;
	}
}

static void net_sleep_ms(unsigned int msec) {
	Sleep(msec);
}
#else
typedef mtx_t net_mtx_t;
typedef cnd_t net_cnd_t;
typedef thrd_t net_thrd_t;

static void net_mtx_init(net_mtx_t *mutex) {
	mtx_init(mutex, mtx_plain);
}

static void net_mtx_destroy(net_mtx_t *mutex) {
	mtx_destroy(mutex);
}

static void net_mtx_lock(net_mtx_t *mutex) {
	mtx_lock(mutex);
}

static void net_mtx_unlock(net_mtx_t *mutex) {
	mtx_unlock(mutex);
}

static void net_cnd_init(net_cnd_t *cond) {
	cnd_init(cond);
}

static void net_cnd_destroy(net_cnd_t *cond) {
	cnd_destroy(cond);
}

static void net_cnd_signal(net_cnd_t *cond) {
	cnd_signal(cond);
}

static void net_cnd_broadcast(net_cnd_t *cond) {
	cnd_broadcast(cond);
}

static void net_cnd_wait(net_cnd_t *cond, net_mtx_t *mutex) {
	cnd_wait(cond, mutex);
}

static qboolean net_thrd_create(net_thrd_t *thread, int (*func)(void *), void *arg) {
	return (thrd_create(thread, func, arg) == thrd_success) ? qtrue : qfalse;
}

static void net_thrd_join(net_thrd_t *thread, int *result) {
	thrd_join(*thread, result);
}

static void net_sleep_ms(unsigned int msec) {
	struct timespec ts;

	ts.tv_sec = msec / 1000;
	ts.tv_nsec = (msec % 1000) * 1000000;
	thrd_sleep(&ts, NULL);
}
#endif

#define POLL_MSEC 100
#define HTTPSRV_CONN_LIMIT 64 /* simultaneous connections limit */
#define HTTPSRV_READ_LIMIT 2048	/* HTTP request size limit */
#define HTTPSRV_TIMEOUT_MS 10000

static size_t mgstr2str(char *out, size_t outlen, const struct mg_str *in) {
	size_t cpylen = in->len;
	if (cpylen > outlen - 1) cpylen = outlen - 1;

	memcpy(out, in->buf, cpylen);
	out[cpylen] = '\0';

	return cpylen;
}

/*
========================================================
Webserver
========================================================
*/
#define HTTPSRV_STDPORT 18200

static struct {
	net_thrd_t thread;
	volatile qboolean end_poll_loop;

	struct mg_mgr mgr;
	struct mg_connection *con;
	qboolean running;
	int port;

	struct {
		net_mtx_t mutex;
		net_cnd_t cv_processed;
		qboolean processed;

		char reqPath[MAX_OSPATH];
		char filePath[MAX_OSPATH];
		qboolean allowed;
	} event;
	
	/* connected clients. NA_BAD means slot is not used */
	net_mtx_t m_clients;
	netadr_t clients[MAX_CLIENTS];

	/* debug */
	qboolean debug;
	unsigned int poll_delay_ms;
} srv;

static void NET_HTTP_ServerProcessEvent(void) {
	if (!srv.running) {
		return;
	}

	net_mtx_lock(&srv.event.mutex);

	if (!srv.event.processed) {
		const char *filePath = FS_VerifyDownloadPath(srv.event.reqPath);
		if (filePath) {
			srv.event.allowed = qtrue;
			Q_strncpyz(srv.event.filePath, filePath, sizeof(srv.event.filePath));
		} else {
			srv.event.allowed = qfalse;
		}

		/* notify thread about processed event */
		srv.event.processed = qtrue;
		net_cnd_signal(&srv.event.cv_processed);
	}
	
	net_mtx_unlock(&srv.event.mutex);
}

void NET_HTTP_AllowClient(int clientNum, netadr_t addr) {
	if (!srv.running || clientNum < 0 || clientNum >= MAX_CLIENTS) {
		return;
	}

	if (addr.type == NA_IP) {
		net_mtx_lock(&srv.m_clients);
		srv.clients[clientNum] = addr;
		net_mtx_unlock(&srv.m_clients);
	}
}

void NET_HTTP_DenyClient(int clientNum) {
	if (!srv.running || clientNum < 0 || clientNum >= MAX_CLIENTS) {
		return;
	}

	net_mtx_lock(&srv.m_clients);
	srv.clients[clientNum].type = NA_BAD;
	net_mtx_unlock(&srv.m_clients);
}

static qboolean NET_HTTP_IsMgAddrAllowed(const struct mg_addr *addr) {
	const uint8_t loopback[4] = {127, 0, 0, 1};
	unsigned int i;
	qboolean allowed = qfalse;

	net_mtx_lock(&srv.m_clients);

	if (!memcmp(&addr->addr.ip4, loopback, 4)) {
		allowed = qtrue;
	} else {
		for (i = 0; i < ARRAY_LEN(srv.clients); i++) {
			if (srv.clients[i].type == NA_IP &&
				!memcmp(&addr->addr.ip4, srv.clients[i].ipv._4, 4)) {
				allowed = qtrue;
				break;
			}
		}
	}

	net_mtx_unlock(&srv.m_clients);
	return allowed;
}

static int NET_HTTP_CountMgConnections(const struct mg_mgr *mgr) {
	int numconns = 0;
	struct mg_connection *c;
	for (c = mgr->conns; c != NULL; c = c->next) {
		numconns++;
	}
	return numconns;
}

static void NET_HTTP_ServerEvent(struct mg_connection *nc, int ev, void *ev_data) {
	int64_t now;
	
	switch(ev) {
		case MG_EV_ERROR: {
			MG_ERROR(("EV_ERROR: %s", (char *)ev_data));
			break;
		}
		case MG_EV_POLL: {
			int64_t last_progress;

			if (nc->is_accepted && nc->pfn_data == NULL && !nc->is_draining) {
				memcpy(&last_progress, nc->data, sizeof(last_progress));
				now = mg_millis();

				if (now - last_progress > HTTPSRV_TIMEOUT_MS) {
					mg_http_reply(nc, 408, "Connection: close\r\n", "");
					nc->is_draining = 1;
				}
			}

			if (srv.poll_delay_ms > 0) {
				/* debug rate limiting */
				net_sleep_ms(srv.poll_delay_ms);
			}
			break;
		}
		case MG_EV_ACCEPT: {
			if (nc->rem.is_ip6) {
				MG_INFO(("Connection dropped: IPv6 not allowed"));
				mg_http_reply(nc, 403, NULL, ""); /* 403 - Forbidden */
				nc->is_draining = 1;
				return;
			}

			if (NET_HTTP_CountMgConnections(nc->mgr) > HTTPSRV_CONN_LIMIT + 1) {
				MG_INFO(("Connection dropped: Too many connections"));
				mg_http_reply(nc, 503, NULL, ""); /* 503 - Service Unavailable */
				nc->is_draining = 1;
				return;
			}

			if (!NET_HTTP_IsMgAddrAllowed(&nc->rem) && !srv.debug) {
				MG_INFO(("Connection dropped: IP not connected to game server"));
				mg_http_reply(nc, 403, NULL, ""); /* 403 - Forbidden */
				nc->is_draining = 1;
				return;
			}

			/* store last progress time in nc->data */
			now = mg_millis();
			memcpy(nc->data, &now, sizeof(now));
			break;
		}
		case MG_EV_READ: {
			/* MG_EV_READ events are received on socket reads.
			   MG_EV_HTTP_MSG is only received once HTTP request has been fully read. */
			if (nc->recv.len > HTTPSRV_READ_LIMIT) {
				MG_ERROR(("Msg too large"));
				nc->is_draining = 1;
			}

			/* store last progress time in nc->data */
			now = mg_millis();
			memcpy(nc->data, &now, sizeof(now));
			break;
		}
		case MG_EV_HTTP_MSG: {
			struct mg_http_message *hm = (struct mg_http_message *) ev_data;
			struct mg_http_serve_opts opts;
			char filePath[MAX_OSPATH];
			qboolean allowed = qfalse;

			/* wait for free event, set event, wait for result, free event */
			net_mtx_lock(&srv.event.mutex);

			if (srv.end_poll_loop) {
				net_mtx_unlock(&srv.event.mutex);
				nc->is_closing = 1;
				break;
			}

			srv.event.processed = qfalse;
			srv.event.allowed = qfalse;

			mgstr2str(srv.event.reqPath, sizeof(srv.event.reqPath), &hm->uri);
			memmove(srv.event.reqPath, srv.event.reqPath + 1, strlen(srv.event.reqPath));

			while (!srv.event.processed && !srv.end_poll_loop) {
				net_cnd_wait(&srv.event.cv_processed, &srv.event.mutex);
			}

			if (!srv.end_poll_loop && srv.event.allowed) {
				Q_strncpyz(filePath, srv.event.filePath, sizeof(filePath));
				allowed = qtrue;
			}
			net_mtx_unlock(&srv.event.mutex);

			if (srv.end_poll_loop) {
				nc->is_closing = 1;
				break;
			}

			if (allowed) {
				memset(&opts, 0, sizeof(opts));
				opts.mime_types = "pk3=application/octet-stream";
				mg_http_serve_file(nc, hm, filePath, &opts);
			} else {
				mg_http_reply(nc, 403, NULL, "");
				nc->is_draining = 1;
			}
			break;
		}
	}
}

static int NET_HTTP_ServerPollLoop(void *arg) {
	for (;;) {
		mg_mgr_poll(&srv.mgr, POLL_MSEC);

		if (srv.end_poll_loop) {
			break;
		}
	}
	return 0;
}

/*
====================
NET_HTTP_StartServer
====================
*/
int NET_HTTP_StartServer(int port) {
	unsigned int i;
	
	if (srv.running)
		return srv.port;

	if (port < 0 || port > 65535) {
		port = 0;
	}

	srv.debug = Cvar_VariableIntegerValue("mg_debug");
	srv.poll_delay_ms = Cvar_VariableIntegerValue("mg_throttle");

	/* Initialize synchronization primitives */
	net_mtx_init(&srv.event.mutex);
	net_cnd_init(&srv.event.cv_processed);
	net_mtx_init(&srv.m_clients);

	mg_mgr_init(&srv.mgr);

	if (port) {
		srv.con = mg_http_listen(&srv.mgr, va("0.0.0.0:%i", port), NET_HTTP_ServerEvent, NULL);
	} else {
		for (port = HTTPSRV_STDPORT; port <= HTTPSRV_STDPORT + 15; port++) {
			srv.con = mg_http_listen(&srv.mgr, va("0.0.0.0:%i", port), NET_HTTP_ServerEvent, NULL);
			if (srv.con) break;
		}
	}

	if (srv.con) {
		/* reset event */
		srv.event.processed = qtrue;
		srv.event.allowed = qfalse;

		for (i = 0; i < ARRAY_LEN(srv.clients); i++) {
			srv.clients[i].type = NA_BAD;
		}

		/* start polling thread */
		srv.end_poll_loop = qfalse;
		srv.running = qtrue;
		srv.port = port;
		if (!net_thrd_create(&srv.thread, NET_HTTP_ServerPollLoop, NULL)) {
			srv.running = qfalse;
			srv.port = 0;
			srv.con = NULL;
			mg_mgr_free(&srv.mgr);
			net_mtx_destroy(&srv.event.mutex);
			net_cnd_destroy(&srv.event.cv_processed);
			net_mtx_destroy(&srv.m_clients);
			Com_Printf(S_COLOR_YELLOW "HTTP Downloads: webserver thread startup failed.\n");
			return 0;
		}

		Com_Printf("HTTP Downloads: webserver running on port %i...\n", port);
		return port;
	} else {
		mg_mgr_free(&srv.mgr);
		net_mtx_destroy(&srv.event.mutex);
		net_cnd_destroy(&srv.event.cv_processed);
		net_mtx_destroy(&srv.m_clients);
		Com_Printf(S_COLOR_YELLOW "HTTP Downloads: webserver startup failed.\n");
		return 0;
	}
}

/*
====================
NET_HTTP_StopServer
====================
*/
void NET_HTTP_StopServer(void) {
	if (!srv.running)
		return;

	Com_Printf("HTTP Downloads: shutting down webserver...\n");

	srv.end_poll_loop = qtrue;

	/* Wake a request handler that may be waiting for main-loop processing. */
	net_mtx_lock(&srv.event.mutex);
	srv.event.processed = qtrue;
	net_cnd_broadcast(&srv.event.cv_processed);
	net_mtx_unlock(&srv.event.mutex);

	net_thrd_join(&srv.thread, NULL);

	mg_mgr_free(&srv.mgr);
	
	net_mtx_destroy(&srv.event.mutex);
	net_cnd_destroy(&srv.event.cv_processed);
	net_mtx_destroy(&srv.m_clients);

	srv.con = NULL;
	srv.running = qfalse;
	srv.port = 0;
}

#ifndef DEDICATED
/*
========================================================
Clientside Downloads
========================================================
*/
#define MAX_PARALLEL_DOWNLOADS 8

static net_mtx_t m_cldls;
static qboolean m_cldlsInitialized = qfalse;

typedef struct clientDL_s {
	struct mg_mgr mgr;
	struct mg_connection *con;

	qboolean inuse;
	qboolean downloading;
	qboolean thread_running;
	qboolean headers_parsed;

	net_thrd_t thread;
	volatile qboolean end_poll_loop;

	FILE *file;
	size_t total_bytes, downloaded_bytes;
	dl_ended_callback ended_callback;
	dl_status_callback status_callback;

	char url[MAX_STRING_CHARS];

	qboolean error;
	char err_msg[256];
} clientDL_t;

static clientDL_t cldls[MAX_PARALLEL_DOWNLOADS];

static void NET_HTTP_DownloadProcessEvent(void) {
	size_t i;

	if (!m_cldlsInitialized) {
		return;
	}

	for (i = 0; i < ARRAY_LEN(cldls); i++) {
		clientDL_t *cldl = &cldls[i];
		dl_ended_callback ended_callback = NULL;
		dl_status_callback status_callback = NULL;
		qboolean finished = qfalse;
		qboolean success = qfalse;
		size_t total_bytes = 0, downloaded_bytes = 0;
		char err_msg[sizeof(cldl->err_msg)];

		err_msg[0] = '\0';

		net_mtx_lock(&m_cldls);
		if (cldl->inuse) {
			if (cldl->downloading) {
				total_bytes = cldl->total_bytes;
				downloaded_bytes = cldl->downloaded_bytes;
				status_callback = cldl->status_callback;
			} else {
				finished = qtrue;
				success = cldl->error ? qfalse : qtrue;
				ended_callback = cldl->ended_callback;
				Q_strncpyz(err_msg, cldl->err_msg, sizeof(err_msg));
			}
		}
		net_mtx_unlock(&m_cldls);

		if (status_callback && total_bytes > 0) {
			status_callback(total_bytes, downloaded_bytes);
		}

		if (finished) {
			NET_HTTP_StopDownload((dlHandle_t)i);

			if (ended_callback) {
				ended_callback((dlHandle_t)i, success, err_msg);
			}
		}
	}
}

static void NET_HTTP_DownloadRecvData(struct mg_iobuf *io, struct mg_connection *nc) {
	clientDL_t *cldl = (clientDL_t *)nc->fn_data;
	size_t bytesAvailable = io->len;

	if (cldl->downloaded_bytes + bytesAvailable > cldl->total_bytes) {
		bytesAvailable = cldl->total_bytes - cldl->downloaded_bytes;
	}

	if (bytesAvailable > 0) {
		size_t wrote = 0;
		size_t total = 0;
		FILE *f = cldl->file;

		/* Unlock mutex while writing to disk */
		net_mtx_unlock(&m_cldls);
		while (total < bytesAvailable) {
			wrote = fwrite((char *)io->buf + total, 1, bytesAvailable - total, f);
			if (wrote == 0) {
				break;
			}
			total += wrote;
		}
		net_mtx_lock(&m_cldls);

		if (total < bytesAvailable) {
			Q_strncpyz(cldl->err_msg, "HTTP Error: failed to write downloaded data to file", sizeof(cldl->err_msg));
			cldl->error = qtrue;
			nc->is_closing = 1;
			return;
		}

		cldl->downloaded_bytes += total;
		mg_iobuf_del(io, 0, total);
	}

	if (cldl->headers_parsed && cldl->downloaded_bytes >= cldl->total_bytes) {
		nc->is_closing = 1;
	}
}

static void NET_HTTP_DownloadEvent(struct mg_connection *nc, int ev, void *ev_data) {
	clientDL_t *cldl = (clientDL_t *)nc->fn_data;
	struct mg_str host;
	struct mg_iobuf *io;
	struct mg_http_message msg;

	switch (ev) {
	case MG_EV_ERROR: {
		net_mtx_lock(&m_cldls);
		Q_strncpyz(cldl->err_msg, (char *)ev_data, sizeof(cldl->err_msg));
		if (!cldl->err_msg[0]) {
			Q_strncpyz(cldl->err_msg, "HTTP connection error", sizeof(cldl->err_msg));
		}
		cldl->error = qtrue;
		nc->is_closing = 1;
		net_mtx_unlock(&m_cldls);
		break;
	}
	case MG_EV_CONNECT: {
		net_mtx_lock(&m_cldls);
		host = mg_url_host(cldl->url);
		mg_printf(nc,
			"GET %s HTTP/1.0\r\n"
			"Host: %.*s\r\n"
			"User-Agent: " ETe_VERSION "\r\n"
			"\r\n",
			mg_url_uri(cldl->url), (int) host.len, host.buf);
		net_mtx_unlock(&m_cldls);
		break;
	}
	case MG_EV_READ: {
		int status;

		net_mtx_lock(&m_cldls);
		io = &nc->recv;

		if (cldl->error || cldl->end_poll_loop) {
			net_mtx_unlock(&m_cldls);
			break;
		}

		if (!cldl->headers_parsed) {
			status = mg_http_parse((char *)io->buf, io->len, &msg);
			if (status < 0) {
				Q_strncpyz(cldl->err_msg, "HTTP Error: malformed response", sizeof(cldl->err_msg));
				cldl->error = qtrue;
				nc->is_closing = 1;
				net_mtx_unlock(&m_cldls);
				return;
			}
			if (status == 0) {
				net_mtx_unlock(&m_cldls);
				break;
			}

			if (mg_http_status(&msg) != 200) {
				snprintf(cldl->err_msg, sizeof(cldl->err_msg), "HTTP Error: %.*s %.*s",
					(int)msg.uri.len, msg.uri.buf, (int)msg.proto.len, msg.proto.buf);
				cldl->err_msg[sizeof(cldl->err_msg) - 1] = '\0';
				cldl->error = qtrue;
				nc->is_closing = 1;
				net_mtx_unlock(&m_cldls);
				return;
			}

			if (msg.body.len == (size_t)-1) {
				Q_strncpyz(cldl->err_msg, "HTTP Error: response has no Content-Length", sizeof(cldl->err_msg));
				cldl->error = qtrue;
				nc->is_closing = 1;
				net_mtx_unlock(&m_cldls);
				return;
			}

			cldl->total_bytes = msg.body.len;
			cldl->headers_parsed = qtrue;
			mg_iobuf_del(io, 0, msg.head.len);
		}

		NET_HTTP_DownloadRecvData(io, nc);
		net_mtx_unlock(&m_cldls);
		break;
	}
	case MG_EV_CLOSE: {
		net_mtx_lock(&m_cldls);
		if (!cldl->error && (!cldl->headers_parsed || cldl->downloaded_bytes < cldl->total_bytes)) {
			Q_strncpyz(cldl->err_msg, "HTTP Error: incomplete download", sizeof(cldl->err_msg));
			cldl->error = qtrue;
		}
		cldl->downloading = qfalse;
		net_mtx_unlock(&m_cldls);
		break;
	}
	default:
		break;
	}
}

static int NET_HTTP_DownloadPollLoop(void *arg) {
	clientDL_t *cldl = (clientDL_t *)arg;
	for (;;) {
		mg_mgr_poll(&cldl->mgr, POLL_MSEC);

		if (cldl->end_poll_loop) {
			break;
		}
	}
	return 0;
}

/*
====================
NET_HTTP_StartDownload
====================
*/
dlHandle_t NET_HTTP_StartDownload(const char *url, const char *toPath, dl_ended_callback ended_callback, dl_status_callback status_callback) {
	size_t i;
	clientDL_t *cldl = NULL;

	if (!m_cldlsInitialized || !url || !*url || !toPath || !*toPath) {
		return -1;
	}

	net_mtx_lock(&m_cldls);

	/* search for free dl slot */
	for (i = 0; i < ARRAY_LEN(cldls); i++) {
		if (!cldls[i].inuse) {
			cldl = &cldls[i];
			break;
		}
	}

	if (!cldl || strlen(url) >= sizeof(cldl->url)) {
		net_mtx_unlock(&m_cldls);
		return -1;
	}

	FS_CreatePath(toPath);
	cldl->file = Sys_FOpen(toPath, "wb");
	if (!cldl->file) {
		net_mtx_unlock(&m_cldls);
		return -1;
	}

	cldl->inuse = qtrue;
	cldl->downloading = qtrue;
	cldl->thread_running = qfalse;
	cldl->headers_parsed = qfalse;
	cldl->end_poll_loop = qfalse;
	cldl->con = NULL;
	cldl->error = qfalse;
	cldl->downloaded_bytes = 0;
	cldl->total_bytes = 0;
	cldl->err_msg[0] = '\0';
	cldl->ended_callback = ended_callback;
	cldl->status_callback = status_callback;
	Q_strncpyz(cldl->url, url, sizeof(cldl->url));

	mg_mgr_init(&cldl->mgr);

	cldl->con = mg_connect(&cldl->mgr, cldl->url, NET_HTTP_DownloadEvent, (void *)cldl);
	if (!cldl->con) {
		mg_mgr_free(&cldl->mgr);
		fclose(cldl->file);
		cldl->file = NULL;
		cldl->inuse = qfalse;
		net_mtx_unlock(&m_cldls);
		remove(toPath);
		return -1;
	}

	if (!net_thrd_create(&cldl->thread, NET_HTTP_DownloadPollLoop, (void *)cldl)) {
		mg_mgr_free(&cldl->mgr);
		fclose(cldl->file);
		cldl->file = NULL;
		cldl->con = NULL;
		cldl->inuse = qfalse;
		net_mtx_unlock(&m_cldls);
		remove(toPath);
		return -1;
	}
	cldl->thread_running = qtrue;

	net_mtx_unlock(&m_cldls);
	return (dlHandle_t)(cldl - cldls);
}

/*
====================
NET_HTTP_StopDownload
====================
*/
void NET_HTTP_StopDownload(dlHandle_t handle) {
	clientDL_t *cldl;
	
	if (!m_cldlsInitialized || handle < 0 || handle >= (dlHandle_t)ARRAY_LEN(cldls)) {
		return;
	}

	cldl = &cldls[handle];

	net_mtx_lock(&m_cldls);
	if (!cldl->inuse) {
		net_mtx_unlock(&m_cldls);
		return;
	}
	cldl->end_poll_loop = qtrue;
	cldl->downloading = qfalse;
	net_mtx_unlock(&m_cldls);

	if (cldl->thread_running) {
		net_thrd_join(&cldl->thread, NULL);
		cldl->thread_running = qfalse;
	}

	mg_mgr_free(&cldl->mgr);
	cldl->con = NULL;

	if (cldl->file) {
		fclose(cldl->file);
		cldl->file = NULL;
	}

	net_mtx_lock(&m_cldls);
	cldl->inuse = qfalse;
	cldl->error = qfalse;
	cldl->err_msg[0] = '\0';
	cldl->ended_callback = NULL;
	cldl->status_callback = NULL;
	net_mtx_unlock(&m_cldls);
}

#endif /* !DEDICATED */
/*
========================================================
========================================================
*/

/*
====================
NET_HTTP_Init
====================
*/
void NET_HTTP_Init(void) {
	int loglevel;
	Com_DPrintf("Mongoose: " MG_VERSION "\n");
	loglevel = Cvar_VariableIntegerValue("mg_loglevel");
	mg_log_set(loglevel);

#ifndef DEDICATED
	/* Initialize the download mutex natively inside the setup loop */
	if (!m_cldlsInitialized) {
		net_mtx_init(&m_cldls);
		m_cldlsInitialized = qtrue;
	}
#endif
}

/*
====================
NET_HTTP_ProcessEvents
====================
*/
void NET_HTTP_ProcessEvents(void) {
	if (srv.running) {
		NET_HTTP_ServerProcessEvent();
	}

#ifndef DEDICATED
	if (m_cldlsInitialized) {
		NET_HTTP_DownloadProcessEvent();
	}
#endif
}

/*
====================
NET_HTTP_Shutdown
====================
*/
void NET_HTTP_Shutdown(void) {
#ifndef DEDICATED
	size_t i;
#endif
	
	NET_HTTP_StopServer();

#ifndef DEDICATED
	if (m_cldlsInitialized) {
		for (i = 0; i < ARRAY_LEN(cldls); i++) {
			NET_HTTP_StopDownload((dlHandle_t)i);
		}
		
		/* Destroy the download mutex explicitly */
		net_mtx_destroy(&m_cldls);
		m_cldlsInitialized = qfalse;
	}
#endif
}