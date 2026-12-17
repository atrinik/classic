/*************************************************************************
 *           Atrinik, a Multiplayer Online Role Playing Game             *
 *                                                                       *
 *   Copyright (C) 2009-2026 Zoey Rose and Atrinik Development Team      *
 *                                                                       *
 * Fork from Crossfire (Multiplayer game for X-windows).                 *
 *                                                                       *
 * This program is free software; you can redistribute it and/or modify  *
 * it under the terms of the GNU General Public License as published by  *
 * the Free Software Foundation; either version 2 of the License, or     *
 * (at your option) any later version.                                   *
 ************************************************************************/

/**
 * @file
 * Handles the QUIC server directory and its client-side server list.
 */

#include <metaserver.h>
#include <metaserver_options.h>
#include <client.h>
#include <access_attempt.h>
#include <main.h>
#include <wrapper.h>
#include <toolkit/logger.h>
#include <toolkit/access_resolve.h>
#include <access_resolver.h>
#include <toolkit/memory.h>
#include <toolkit/toolkit.h>
#include <openssl/evp.h>
#include <toolkit/curl.h>
#include <toolkit/datetime.h>
#include <toolkit/string.h>
#include <toolkit/metaserver_url.h>
#include "metaserver_directory.h"
#include "metaserver_private.h"

/** Are we connecting to the metaserver? */
static int metaserver_connecting;
/** Mutex to protect ::metaserver_connecting. */
static SDL_Mutex *metaserver_connecting_mutex;
/** The list of the servers. */
static server_struct *server_head;
/** Number of the servers. */
static size_t server_count;
/** Mutex to protect ::server_head and ::server_count. */
static SDL_Mutex *server_head_mutex;
/** Joinable directory worker, retained until completion is observed. */
static SDL_Thread *metaserver_worker;
/** Is metaserver enabled? */
static bool enabled;

/** Main-thread ownership except done/cancelled, protected by the connecting mutex.
 * The worker exclusively owns options/results until done is observed and joined. */
typedef struct metaserver_request {
    client_metaserver_options_t options;
    server_struct *servers;
    metaserver_list_status_t status;
    uint64_t generation;
    bool done;
    bool cancelled;
} metaserver_request_t;

static metaserver_request_t *active_request;
static uint64_t request_generation;
static bool refresh_pending;
static metaserver_provider_t provider;
/** Outcome of the latest completed current refresh (main thread only). */
static metaserver_list_status_t list_status = METASERVER_LIST_OK;

static void metaserver_request_free(metaserver_request_t *request) {
    server_struct *node, *tmp;
    DL_FOREACH_SAFE(request->servers, node, tmp) {
        DL_DELETE(request->servers, node);
        metaserver_server_free(node);
    }
    client_metaserver_options_deinit(&request->options);
    free(request);
}

static void metaserver_invalidate(void) {
    request_generation++;
    refresh_pending = false;
    list_status = METASERVER_LIST_OK;
    SDL_LockMutex(metaserver_connecting_mutex);
    if (active_request != NULL) {
        active_request->cancelled = true;
    }
    metaserver_connecting = 0;
    SDL_UnlockMutex(metaserver_connecting_mutex);
}

#ifndef CLIENT_METASERVER_TESTING
static bool metaserver_etag_valid(const char *value) {
    size_t size = strlen(value);
    if (size < 2 || size > 255 || value[0] != '"' || value[size - 1] != '"') {
        return false;
    }
    for (size_t i = 1; i + 1 < size; i++) {
        unsigned char cp = (unsigned char)value[i];
        if (cp <= 0x20U || cp >= 0x7fU || cp == '"' || cp == '\\') {
            return false;
        }
    }
    return true;
}

static bool metaserver_response_headers_valid(curl_request_t *request) {
    size_t headers_size;
    const char *headers = curl_request_get_header(request, &headers_size);
    if (headers == NULL || headers_size == 0 || headers[headers_size] != '\0') {
        return false;
    }
    size_t pos = 0;
    char line[HUGE_BUF];
    size_t content_types = 0;
    size_t etags = 0;
    while (string_get_word(headers, &pos, '\n', VS(line), 0)) {
        char *cps[2];
        if (string_split(line, cps, arraysize(cps), ':') != arraysize(cps)) {
            continue;
        }
        string_whitespace_trim(cps[0]);
        string_whitespace_trim(cps[1]);
        if (strcasecmp(cps[0], "Content-Type") == 0) {
            content_types++;
            if (strcasecmp(cps[1], "application/xml; charset=utf-8") != 0) {
                return false;
            }
        } else if (strcasecmp(cps[0], "ETag") == 0) {
            etags++;
            if (!metaserver_etag_valid(cps[1])) {
                return false;
            }
        }
    }
    return content_types == 1 && etags == 1;
}

static char *metaserver_cache_path(const client_metaserver_endpoint_t *endpoint) {
    EVP_MD_CTX *context = EVP_MD_CTX_new();
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_size = 0;
    char scope[65];
    bool ok =
        context != NULL && EVP_DigestInit_ex(context, EVP_sha256(), NULL) == 1 &&
        EVP_DigestUpdate(context, endpoint->directory_url, strlen(endpoint->directory_url) + 1) ==
            1 &&
        EVP_DigestUpdate(context,
                         endpoint->rendezvous_origin,
                         strlen(endpoint->rendezvous_origin) + 1) == 1 &&
        EVP_DigestUpdate(context, endpoint->access_origin, strlen(endpoint->access_origin) + 1) ==
            1 &&
        EVP_DigestFinal_ex(context, digest, &digest_size) == 1 && digest_size == 32 &&
        string_tohex(digest, digest_size, VS(scope), false) == 64;
    EVP_MD_CTX_free(context);
    if (!ok) {
        return NULL;
    }
    char relative[HUGE_BUF];
    if (snprintf((relative), sizeof((relative)), DIRECTORY_CACHE "/metaserver-v6-%s.xml", scope) >=
        (int)sizeof(relative)) {
        return NULL;
    }
    return file_path(relative, "wb");
}

static bool metaserver_cached_snapshot(const char *body,
                                       size_t body_size,
                                       metaserver_directory_snapshot_t **snapshot,
                                       bool *current,
                                       uint64_t now) {
    if (!metaserver_directory_parse(body, body_size, snapshot)) {
        return false;
    }
    *current = metaserver_directory_current(*snapshot, now);
    return true;
}

#endif

void metaserver_init(void) {
    server_head = NULL;
    server_count = 0;
    enabled = client_metaserver_options_enabled(&clioption_settings.metaservers);
    metaserver_connecting = enabled ? 1 : 0;
    metaserver_connecting_mutex = SDL_CreateMutex();
    server_head_mutex = SDL_CreateMutex();
    metaserver_worker = NULL;
    active_request = NULL;
    request_generation = 0;
    refresh_pending = false;
    provider = client_metaserver_options_provider(&clioption_settings.metaservers);
    if (metaserver_connecting_mutex == NULL || server_head_mutex == NULL) {
        LOG(ERROR, "Could not create metaserver mutexes: %s", SDL_GetError());
        exit(EXIT_FAILURE);
    }
}

void metaserver_server_free(server_struct *server) {
    HARD_ASSERT(server != NULL);

    free(server->hostname);
    free(server->server_id);
    free(server->quic_certificate_sha256);
    free(server->rendezvous_origin);
    client_access_attempt_clear(&server->access_attempt);
    rendezvous_access_grant_clear(&server->access_grant);
    free(server->name);
    free(server->version);
    free(server->desc);
    free(server);
}

void metaserver_server_add(server_struct *server) {
    HARD_ASSERT(server != NULL);

    SDL_LockMutex(server_head_mutex);
    DL_PREPEND(server_head, server);
    server_count++;
    SDL_UnlockMutex(server_head_mutex);
}

bool metaserver_rendezvous_url(const server_struct *server, char *url, size_t url_size) {
    if (server == NULL || server->server_id == NULL || server->rendezvous_origin == NULL) {
        return false;
    }
    if (server->private_access) {
        return metaserver_url_access(server->rendezvous_origin,
                                     server->server_id,
                                     true,
                                     url,
                                     url_size);
    }
    return metaserver_url_rendezvous(server->rendezvous_origin,
                                     server->server_id,
                                     "client",
                                     url,
                                     url_size);
}

#ifndef CLIENT_METASERVER_TESTING
server_struct *metaserver_access_resolve(const char *code) {
    return metaserver_access_resolve_cancellable(&clioption_settings.metaservers, code, NULL);
}

server_struct *metaserver_access_resolve_cancellable(
    const client_metaserver_options_t *options, const char *code, const curl_cancel_t *cancel) {
    if (!access_code_valid(code, ACCESS_CODE_LENGTH) || curl_cancelled(cancel)) {
        return NULL;
    }
    for (size_t i = options->count; i > 0; i--) {
        const client_metaserver_endpoint_t *endpoint = &options->endpoints[i - 1];
        access_resolved_t resolved;
        if (curl_cancelled(cancel))
            break;
        if (!access_resolve_cancellable(endpoint->access_origin, code, &resolved, cancel)) {
            continue;
        }

        server_struct *server = xcalloc(1, sizeof(*server));
        server->is_meta = true;
        server->direct = true;
        server->access_required = true;
        server->private_access = true;
        server->player_known = false;
        server->server_id = xstrdup(resolved.server_id);
        server->quic_certificate_sha256 = xstrdup(resolved.server_id);
        server->rendezvous_origin = xstrdup(endpoint->access_origin);
        server->name = xstrdup(resolved.name);
        server->version = xstrdup("");
        server->desc = xstrdup("Private server resolved by access code.");
        if (resolved.hostname[0] != '\0') {
            server->hostname = xstrdup(resolved.hostname);
            server->port = resolved.port;
        }
        server->access_grant = resolved.grant;
        memset(&resolved.grant, 0, sizeof(resolved.grant));
        access_resolved_clear(&resolved);
        return server;
    }
    return NULL;
}

#endif

server_struct *server_get_id(size_t num) {
    server_struct *node;
    size_t i;

    SDL_LockMutex(server_head_mutex);
    for (node = server_head, i = 0; node; node = node->next, i++) {
        if (i == num) {
            break;
        }
    }
    SDL_UnlockMutex(server_head_mutex);
    return node;
}

size_t server_get_count(void) {
    SDL_LockMutex(server_head_mutex);
    size_t count = server_count;
    SDL_UnlockMutex(server_head_mutex);
    return count;
}

int ms_connecting(int val) {
    SDL_LockMutex(metaserver_connecting_mutex);
    int connecting = metaserver_connecting;
    if (val != -1) {
        metaserver_connecting = val;
    }
    SDL_UnlockMutex(metaserver_connecting_mutex);
    return connecting;
}

void metaserver_clear_data(void) {
    metaserver_invalidate();
    if (selected_server != NULL) {
        client_access_attempt_clear(&selected_server->access_attempt);
        selected_server = NULL;
    }
    SDL_LockMutex(server_head_mutex);
    server_struct *node, *tmp;
    DL_FOREACH_SAFE(server_head, node, tmp) {
        DL_DELETE(server_head, node);
        metaserver_server_free(node);
    }
    server_count = 0;
    SDL_UnlockMutex(server_head_mutex);
}

void metaserver_deinit(void) {
    access_resolver_deinit();
    metaserver_invalidate();
    if (metaserver_worker != NULL) {
        SDL_WaitThread(metaserver_worker, NULL);
        metaserver_worker = NULL;
        metaserver_request_free(active_request);
        active_request = NULL;
    }

    metaserver_clear_data();
    SDL_DestroyMutex(server_head_mutex);
    SDL_DestroyMutex(metaserver_connecting_mutex);
    server_head_mutex = NULL;
    metaserver_connecting_mutex = NULL;
}

server_struct *metaserver_add(const char *hostname,
                              int port,
                              const char *name,
                              const char *version,
                              const char *desc) {
    server_struct *node = xcalloc(1, sizeof(*node));
    node->port = port;
    node->hostname = xstrdup(hostname);
    node->name = xstrdup(name);
    node->version = xstrdup(version);
    node->desc = xstrdup(desc);

    metaserver_server_add(node);
    return node;
}

#ifdef CLIENT_METASERVER_TESTING
/* The offline lifecycle test owns its transport and completion barriers. */
metaserver_list_status_t metaserver_test_fetch(const client_metaserver_options_t *options,
                                               server_struct **servers);
#endif

static int metaserver_thread(void *data) {
    metaserver_request_t *job = data;

#ifdef CLIENT_METASERVER_TESTING
    job->status = metaserver_test_fetch(&job->options, &job->servers);
#else
    bool listed = false;
    /* Set when a well-formed listing was rejected as dated in the future. */
    bool clock_rejected = false;
    for (size_t i = job->options.count; i > 0; i--) {
        SDL_LockMutex(metaserver_connecting_mutex);
        bool cancelled = job->cancelled;
        SDL_UnlockMutex(metaserver_connecting_mutex);
        if (cancelled) {
            break;
        }
        const client_metaserver_endpoint_t *endpoint = &job->options.endpoints[i - 1];
        time_t current_time = time(NULL);
        if (current_time < 0) {
            continue;
        }
        uint64_t now = (uint64_t)current_time;
        char *cache_path = metaserver_cache_path(endpoint);
        char *cached_body = NULL;
        size_t cached_body_size = 0;
        metaserver_directory_snapshot_t *cached_snapshot = NULL;
        bool cache_current = false;
        bool cache_valid = cache_path != NULL &&
                           curl_cache_read(cache_path,
                                           METASERVER_DIRECTORY_BODY_MAX,
                                           &cached_body,
                                           &cached_body_size) &&
                           metaserver_cached_snapshot(cached_body,
                                                      cached_body_size,
                                                      &cached_snapshot,
                                                      &cache_current,
                                                      now);

        curl_request_t *request =
            curl_request_create_with_origin(endpoint->directory_url,
                                             CURL_PKEY_TRUST_SYSTEM,
                                             "client.metaserver");
        curl_request_set_follow_redirects(request, false);
        curl_request_set_max_body(request, METASERVER_DIRECTORY_BODY_MAX);
        curl_request_set_max_header(request, 16384);
        curl_request_set_timeout(request, 15000);
        if (cache_valid) {
            curl_request_set_path(request, cache_path);
        }
        curl_request_do_get(request);
        size_t body_size;
        char *body = curl_request_get_body(request, &body_size);
        int http_code = curl_request_get_http_code(request);
        bool parsed = false;
        if (curl_request_get_state(request) == CURL_STATE_OK && body != NULL &&
            (http_code == 200 || http_code == 304)) {
            metaserver_directory_snapshot_t *received_snapshot = NULL;
            bool received_current = false;
            bool received_valid = metaserver_cached_snapshot(body,
                                                             body_size,
                                                             &received_snapshot,
                                                             &received_current,
                                                             now);
            bool response_valid =
                http_code == 304 || (metaserver_response_headers_valid(request) &&
                                     metaserver_directory_replacement_valid(received_snapshot,
                                                                            body,
                                                                            body_size,
                                                                            cached_snapshot,
                                                                            cached_body,
                                                                            cached_body_size));
            /* Only an otherwise acceptable listing dated beyond the skew
             * allowance proves the local clock wrong; an expired one may be
             * stale on the server side. */
            if (received_valid && response_valid &&
                metaserver_directory_freshness(received_snapshot, now) ==
                    METASERVER_DIRECTORY_FUTURE) {
                clock_rejected = true;
            }
            if (received_valid && received_current && response_valid) {
                uint64_t accepted_generation;
                parsed = metaserver_direct_parse(body,
                                                 body_size,
                                                 endpoint->rendezvous_origin,
                                                 now,
                                                 cache_valid ? cached_snapshot->generation : 0,
                                                 &accepted_generation,
                                                 &job->servers);
                if (parsed && http_code == 200 && !curl_request_cache_commit(request)) {
                    LOG(ERROR, "Could not persist the validated metaserver directory cache");
                }
            }
            metaserver_directory_free(received_snapshot);
        }
        curl_request_free(request);
        if (!parsed && cache_valid && cache_current) {
            uint64_t accepted_generation;
            parsed = metaserver_direct_parse(cached_body,
                                             cached_body_size,
                                             endpoint->rendezvous_origin,
                                             now,
                                             cached_snapshot->generation,
                                             &accepted_generation,
                                             &job->servers);
        }
        if (!parsed && cache_valid &&
            metaserver_directory_freshness(cached_snapshot, now) == METASERVER_DIRECTORY_FUTURE) {
            clock_rejected = true;
        }
        metaserver_directory_free(cached_snapshot);
        free(cached_body);
        free(cache_path);
        if (parsed) {
            listed = true;
            break;
        }
    }
    if (job->options.count > 0 && !listed) {
        job->status = clock_rejected ? METASERVER_LIST_CLOCK : METASERVER_LIST_UNAVAILABLE;
    }

#endif
    SDL_LockMutex(metaserver_connecting_mutex);
    job->done = true;
    SDL_UnlockMutex(metaserver_connecting_mutex);
    return 0;
}

void metaserver_poll(void) {
    if (active_request != NULL) {
        SDL_LockMutex(metaserver_connecting_mutex);
        bool done = active_request->done;
        SDL_UnlockMutex(metaserver_connecting_mutex);
        if (!done) {
            return;
        }
        SDL_WaitThread(metaserver_worker, NULL);
        metaserver_worker = NULL;
        if (active_request->generation == request_generation) {
            /* Prepend directory entries, preserving both directory order and
             * manually configured --server entries already in the list. */
            server_struct *node;
            while (active_request->servers != NULL) {
                node = active_request->servers->prev;
                DL_DELETE(active_request->servers, node);
                metaserver_server_add(node);
            }
            list_status = active_request->status;
            ms_connecting(0);
        }
        metaserver_request_free(active_request);
        active_request = NULL;
    }
    if (!refresh_pending) {
        return;
    }
    refresh_pending = false;
    active_request = xcalloc(1, sizeof(*active_request));
    active_request->generation = request_generation;
    client_metaserver_options_copy(&active_request->options, &clioption_settings.metaservers);
    metaserver_worker = SDL_CreateThread(metaserver_thread, "metaserver", active_request);
    if (metaserver_worker == NULL) {
        LOG(ERROR, "Metaserver thread creation failed: %s", SDL_GetError());
        metaserver_request_free(active_request);
        active_request = NULL;
        list_status = METASERVER_LIST_UNAVAILABLE;
        ms_connecting(0);
    }
}

void metaserver_get_servers(void) {
    if (!enabled) {
        return;
    }
    metaserver_invalidate();
    refresh_pending = true;
    ms_connecting(1);
    metaserver_poll();
}

metaserver_list_status_t metaserver_list_status(void) {
    return list_status;
}

metaserver_provider_t metaserver_get_provider(void) {
    return provider;
}

void metaserver_toggle_provider(void) {
    provider = provider == METASERVER_PROVIDER_DEFAULT ? METASERVER_PROVIDER_DEV
                                                      : METASERVER_PROVIDER_DEFAULT;
    access_resolver_cancel_all();
    metaserver_clear_data();
    client_metaserver_options_replace_provider(&clioption_settings.metaservers, provider);
    enabled = true;
    /* The intro requests ST_META to rebuild CLI entries and queue discovery. */
    ms_connecting(1);
}
