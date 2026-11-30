/* SPDX-License-Identifier: MIT
 * NSD transport for PipeWire 1.6.9 sink modules. No multicast or Avahi here.
 */
#include <time.h>
#include <stdio.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>
#include <pipewire/impl.h>
#include <spa/param/audio/format-utils.h>
#define ERROR(...) __android_log_print(ANDROID_LOG_ERROR, "MatonNetworkAudio", __VA_ARGS__)
static time_t monotonic_seconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) { ERROR("clock_gettime errno=%d", errno); return 0; }
    return now.tv_sec;
}
struct speaker {
    struct speaker *next;
    char *id, *args, *kind;
    struct pw_impl_module *module;
    struct spa_hook listener;
    bool changed, removed;
    time_t refreshed;
    /* A failed receiver waits until it re-announces itself or the user asks again. */
    bool failed;
    char *attempt;
    /* Probe: silence played into a fresh sink; usable once it survives PROBE_SECONDS. */
    struct pw_stream *probe;
    struct spa_hook probe_listener;
    time_t streaming, started;
    char *node_name;
    bool usable;
};
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static struct speaker *speakers;
static struct pw_loop *loop;
static struct pw_impl_metadata *metadata;
static struct spa_hook metadata_listener, module_listener;
static struct pw_context *context;
static struct spa_source *event, *timer;
/* Stock sinks contact the receiver only when audio flows, and destroy themselves
 * within a second or two when it refuses. Surviving this long while playing means
 * it accepted us. */
#define PROBE_SECONDS 5
#define PROBE_TIMEOUT_SECONDS 20
#define USABLE_PREFIX "usable/"
static struct pw_core *probe_core;

/* "usable/<node.name>" in our metadata tells the HAL to show the sink to Android. */
static void set_usable(struct speaker *s, bool usable) {
    if (s->usable == usable || !s->node_name || !metadata) return;
    s->usable = usable;
    char *key = NULL;
    if (asprintf(&key, USABLE_PREFIX "%s", s->node_name) < 0) {
        ERROR("usable key allocation id=%s errno=%d", s->id, errno); return;
    }
    int res = pw_impl_metadata_set_property(metadata, PW_ID_CORE, key,
                                            usable ? "Spa:String" : NULL, usable ? "true" : NULL);
    if (res < 0) ERROR("usable flag id=%s result=%d", s->id, res);
    free(key);
}
static void stop_probe(struct speaker *s) {
    if (!s->probe) return;
    spa_hook_remove(&s->probe_listener);
    pw_stream_destroy(s->probe);
    s->probe = NULL;
}
static void probe_state(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error) {
    struct speaker *s = data;
    (void)old;
    if (state == PW_STREAM_STATE_STREAMING && !s->streaming) s->streaming = monotonic_seconds();
    if (state == PW_STREAM_STATE_ERROR) ERROR("probe stream id=%s error=%s", s->id, error ? error : "unknown");
}
static void probe_process(void *data) {
    struct speaker *s = data;
    struct pw_buffer *b = pw_stream_dequeue_buffer(s->probe);
    if (!b) return;
    struct spa_data *d = &b->buffer->datas[0];
    if (d->data) {
        uint32_t size = d->maxsize;
        if (b->requested) size = SPA_MIN(size, (uint32_t)(b->requested * 2 * sizeof(float)));
        memset(d->data, 0, size);
        d->chunk->offset = 0; d->chunk->stride = 2 * sizeof(float); d->chunk->size = size;
    }
    pw_stream_queue_buffer(s->probe, b);
}
static const struct pw_stream_events probe_events = {
    PW_VERSION_STREAM_EVENTS, .state_changed = probe_state, .process = probe_process,
};
static void start_probe(struct speaker *s) {
    struct pw_properties *args = pw_properties_new_string(s->args);
    const char *name = args ? pw_properties_get(args, PW_KEY_NODE_NAME) : NULL;
    free(s->node_name);
    s->node_name = name ? strdup(name) : NULL;
    pw_properties_free(args);
    if (!s->node_name) { ERROR("speaker id=%s has no node.name; cannot probe", s->id); return; }
    if (!probe_core) probe_core = pw_context_connect_self(context, NULL, 0);
    if (!probe_core) { ERROR("probe core connect failed errno=%d", errno); return; }
    s->probe = pw_stream_new(probe_core, "network-speaker-probe", pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
            PW_KEY_TARGET_OBJECT, s->node_name, PW_KEY_NODE_DONT_RECONNECT, "true", NULL));
    if (!s->probe) { ERROR("probe stream id=%s errno=%d", s->id, errno); return; }
    pw_stream_add_listener(s->probe, &s->probe_listener, &probe_events, s);
    uint8_t buffer[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const struct spa_pod *params[1] = { spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat,
            &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .channels = 2, .rate = 44100)) };
    s->streaming = 0;
    s->started = monotonic_seconds();
    int res = pw_stream_connect(s->probe, PW_DIRECTION_OUTPUT, PW_ID_ANY,
            PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, 1);
    if (res < 0) { ERROR("probe connect id=%s result=%d", s->id, res); stop_probe(s); }
}
/* Runs every reconcile tick for a loaded sink that is not yet usable. */
static void check_probe(struct speaker *s) {
    time_t now = monotonic_seconds();
    if (!s->probe) {
        if (!s->usable) start_probe(s);
        return;
    }
    if (s->streaming && now - s->streaming >= PROBE_SECONDS) {
        stop_probe(s);
        set_usable(s, true);
    } else if (now - s->started >= PROBE_TIMEOUT_SECONDS) {
        ERROR("probe id=%s never started streaming; waiting for re-announce or retry", s->id);
        stop_probe(s);
        spa_hook_remove(&s->listener);
        pw_impl_module_destroy(s->module);
        s->module = NULL;
        s->failed = true;
    }
}
static void destroyed(void *data) {
    struct speaker *s = data;
    spa_hook_remove(&s->listener);
    s->module = NULL;
    stop_probe(s);
    set_usable(s, false);
    s->failed = true;
    ERROR("sink module destroyed id=%s; waiting for re-announce or retry", s->id);
}
static const struct pw_impl_module_events events = {
    .version = PW_VERSION_IMPL_MODULE_EVENTS, .destroy = destroyed,
};
static void reconcile(void *unused, uint64_t count) {
    (void)unused; (void)count;
    pthread_mutex_lock(&mutex);
    struct speaker **p = &speakers;
    while (*p) {
        struct speaker *s = *p;
        if (monotonic_seconds() - s->refreshed > 15) s->removed = true;
        if ((s->changed || s->removed) && s->module) {
            spa_hook_remove(&s->listener);
            pw_impl_module_destroy(s->module);
            s->module = NULL;
            stop_probe(s);
            set_usable(s, false);
        }
        if (s->removed) {
            *p = s->next;
            free(s->id); free(s->args); free(s->kind); free(s->node_name); free(s->attempt); free(s);
            continue;
        }
        if (s->changed) s->failed = false;
        s->changed = false;
        if (!s->module && !s->failed) {
            const char *name = strcmp(s->kind, "raop") == 0 ?
                "libpipewire-module-raop-sink" : "libpipewire-module-maton-snapcast";
            s->module = pw_context_load_module(context, name, s->args, NULL);
            if (!s->module) ERROR("optional module=%s id=%s load failed errno=%d (%s)",
                                 name, s->id, errno, strerror(errno));
            else pw_impl_module_add_listener(s->module, &s->listener, &events, s);
        }
        if (s->module) check_probe(s);
        p = &s->next;
    }
    pthread_mutex_unlock(&mutex);
}
static void wake(void *data, uint64_t count) { reconcile(data, count); }
static int update(const char *command, const char *json) {
    struct pw_properties *props = pw_properties_new_string(json);
    if (!props) { ERROR("cannot parse network speaker request errno=%d", errno); return -EINVAL; }
    pw_properties_set(props, "_lease", NULL);
    /* "_attempt" changes when the user picks the speaker again; it is not a sink argument. */
    const char *attempt_value = pw_properties_get(props, "_attempt");
    char *attempt = attempt_value ? strdup(attempt_value) : NULL;
    if (attempt_value && !attempt) { pw_properties_free(props); ERROR("attempt allocation failed errno=%d", errno); return -ENOMEM; }
    pw_properties_set(props, "_attempt", NULL);
    char *canonical = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&canonical, &size);
    if (!f) { free(attempt); pw_properties_free(props); ERROR("network serialization failed errno=%d", errno); return -ENOMEM; }
    fputc('{', f); pw_properties_serialize_dict(f, &props->dict, 0); fputc('}', f);
    if (fclose(f) < 0) { free(attempt); free(canonical); pw_properties_free(props); ERROR("network serialization close errno=%d", errno); return -EIO; }
    json = canonical;
    const char *id = pw_properties_get(props, "id");
    const char *kind = pw_properties_get(props, "kind");
    bool reset = strcmp(command, "network_reset") == 0;
    bool remove = strcmp(command, "network_remove") == 0 || pw_properties_get_bool(props, "_removed", false);
    if (!reset && (!id || (!remove && (!kind ||
            (strcmp(kind, "raop") && strcmp(kind, "snapcast")))))) {
        ERROR("invalid network speaker command=%s", command);
        free(attempt); free(canonical); pw_properties_free(props); return -EINVAL;
    }
    pthread_mutex_lock(&mutex);
    struct speaker *s;
    for (s = speakers; s; s = s->next) {
        if (reset) s->removed = true;
        else if (!strcmp(s->id, id)) break;
    }
    if (!reset && !remove) {
        if (!s) {
            s = calloc(1, sizeof(*s));
            if (s) s->id = strdup(id);
            if (!s || !s->id) { free(s); goto nomem; }
            s->next = speakers; speakers = s;
        }
        if (!s->args || strcmp(s->args, json)) {
            char *args = strdup(json), *type = strdup(kind);
            if (!args || !type) { free(args); free(type); goto nomem; }
            free(s->args); free(s->kind); s->args = args; s->kind = type; s->changed = true;
        }
        if (attempt && (!s->attempt || strcmp(s->attempt, attempt))) {
            free(s->attempt); s->attempt = attempt; attempt = NULL;
            s->failed = false;
        }
        s->removed = false;
        s->refreshed = monotonic_seconds();
    } else if (s && remove) s->removed = true;
    pw_loop_signal_event(loop, event);
    pthread_mutex_unlock(&mutex);
    free(attempt); free(canonical); pw_properties_free(props);
    return 0;
nomem:
    ERROR("network speaker allocation failed errno=%d", errno);
    /* Drop a newly allocated incomplete record before the loop sees it. */
    if (s && !s->args) s->removed = true;
    pw_loop_signal_event(loop, event);
    pthread_mutex_unlock(&mutex); free(attempt); free(canonical); pw_properties_free(props); return -ENOMEM;
}

static int property(void *data, uint32_t subject, const char *key, const char *type, const char *value) {
    (void)data; (void)subject; (void)type;
    if (!key || !value) return 0;
    if (!strncmp(key, USABLE_PREFIX, strlen(USABLE_PREFIX))) return 0; /* our own flags */
    int res = update(!strcmp(key, "_reset") ? "network_reset" : "network_upsert", value);
    if (res < 0) ERROR("network metadata update key=%s result=%d", key, res);
    return 0;
}
static void cleanup(void *data) {
    (void)data;
    spa_hook_remove(&module_listener);
    if (metadata) { spa_hook_remove(&metadata_listener); pw_impl_metadata_destroy(metadata); metadata = NULL; }
    if (timer) pw_loop_destroy_source(loop, timer);
    if (event) pw_loop_destroy_source(loop, event);
    for (struct speaker *s = speakers; s; s = s->next) s->removed = true;
    reconcile(NULL, 0);
    if (probe_core) { pw_core_disconnect(probe_core); probe_core = NULL; }
}
SPA_EXPORT int pipewire__module_init(struct pw_impl_module *module, const char *args) {
    (void)args;
    context = pw_impl_module_get_context(module);
    loop = pw_context_get_main_loop(context);
    event = pw_loop_add_event(loop, wake, NULL);
    timer = pw_loop_add_timer(loop, reconcile, NULL);
    if (!event || !timer) goto fail;
    struct timespec delay = {3, 0};
    int res = pw_loop_update_timer(loop, timer, &delay, &delay, false);
    if (res < 0) { errno = -res; goto fail; }
    metadata = pw_context_create_metadata(context, "matonos-network-speakers", NULL, 0);
    if (!metadata) goto fail;
    static const struct pw_impl_metadata_events metadata_events = {
        .version = PW_VERSION_IMPL_METADATA_EVENTS, .property = property,
    };
    pw_impl_metadata_add_listener(metadata, &metadata_listener, &metadata_events, NULL);
    res = pw_impl_metadata_register(metadata, NULL);
    if (res < 0) { errno = -res; goto fail; }
    static const struct pw_impl_module_events module_events = {
        .version = PW_VERSION_IMPL_MODULE_EVENTS, .destroy = cleanup,
    };
    pw_impl_module_add_listener(module, &module_listener, &module_events, NULL);
    return 0;
fail:
    ERROR("network module startup failed errno=%d (%s)", errno, strerror(errno));
    if (metadata) { spa_hook_remove(&metadata_listener); pw_impl_metadata_destroy(metadata); metadata = NULL; }
    if (timer) pw_loop_destroy_source(loop, timer);
    if (event) pw_loop_destroy_source(loop, event);
    return -EIO;
}
