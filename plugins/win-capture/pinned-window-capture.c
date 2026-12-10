#include <obs-module.h>
#include <util/platform.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

struct winrt_capture;
typedef BOOL (*capture_supported_t)(void);
typedef struct winrt_capture *(*init_window_t)(BOOL, HWND, BOOL, BOOL);
typedef void (*free_capture_t)(struct winrt_capture *);
typedef BOOL (*capture_active_t)(const struct winrt_capture *);
typedef void (*render_capture_t)(struct winrt_capture *);
typedef uint32_t (*capture_size_t)(const struct winrt_capture *);

struct capture_exports {
	capture_supported_t winrt_capture_supported;
	init_window_t winrt_capture_init_window;
	free_capture_t winrt_capture_free;
	capture_active_t winrt_capture_active;
	render_capture_t winrt_capture_render;
	capture_size_t winrt_capture_width;
	capture_size_t winrt_capture_height;
};

struct pinned_window_capture {
	obs_source_t *source;
	HWND window;
	DWORD pid;
	DWORD thread_id;
	bool cursor;
	bool attempted;
	void *module;
	struct capture_exports exports;
	struct winrt_capture *capture;
};

static bool same_window(const struct pinned_window_capture *source)
{
	DWORD pid = 0;
	const DWORD thread_id = GetWindowThreadProcessId(source->window, &pid);
	return thread_id != 0 && thread_id == source->thread_id && pid == source->pid &&
	       GetAncestor(source->window, GA_ROOT) == source->window;
}

static bool window_visible(const struct pinned_window_capture *source)
{
	return same_window(source) && IsWindowVisible(source->window) && !IsIconic(source->window);
}

static bool load_capture_exports(struct pinned_window_capture *source)
{
	source->module = os_dlopen("libobs-winrt");
	if (!source->module)
		return false;

#define LOAD_CAPTURE_EXPORT(type, name)                                                     \
	do {                                                                                \
		source->exports.name = (type)os_dlsym(source->module, #name);                \
		if (!source->exports.name)                                                  \
			return false;                                                      \
	} while (false)

	LOAD_CAPTURE_EXPORT(capture_supported_t, winrt_capture_supported);
	LOAD_CAPTURE_EXPORT(init_window_t, winrt_capture_init_window);
	LOAD_CAPTURE_EXPORT(free_capture_t, winrt_capture_free);
	LOAD_CAPTURE_EXPORT(capture_active_t, winrt_capture_active);
	LOAD_CAPTURE_EXPORT(render_capture_t, winrt_capture_render);
	LOAD_CAPTURE_EXPORT(capture_size_t, winrt_capture_width);
	LOAD_CAPTURE_EXPORT(capture_size_t, winrt_capture_height);
#undef LOAD_CAPTURE_EXPORT

	return source->exports.winrt_capture_supported();
}

static const char *capture_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("WindowCapture");
}

static void get_capture_status(void *data, calldata_t *params)
{
	struct pinned_window_capture *source = data;
	obs_enter_graphics();
	const bool active = source->capture && source->exports.winrt_capture_active(source->capture);
	const bool available = window_visible(source) && (!source->attempted || active);
	const bool ready = active && source->exports.winrt_capture_width(source->capture) != 0 &&
			   source->exports.winrt_capture_height(source->capture) != 0;
	obs_leave_graphics();

	calldata_set_bool(params, "available", available);
	calldata_set_bool(params, "ready", available && ready);
}

static void *capture_create(obs_data_t *settings, obs_source_t *obs_source)
{
	struct pinned_window_capture *source = bzalloc(sizeof(*source));
	source->source = obs_source;
	source->window = (HWND)(uintptr_t)obs_data_get_int(settings, "hwnd");
	source->pid = (DWORD)obs_data_get_int(settings, "pid");
	source->thread_id = (DWORD)obs_data_get_int(settings, "thread_id");
	source->cursor = obs_data_get_bool(settings, "cursor");
	if (!window_visible(source) || !load_capture_exports(source)) {
		if (source->module)
			os_dlclose(source->module);
		bfree(source);
		return NULL;
	}

	proc_handler_add(obs_source_get_proc_handler(obs_source), "void get_capture_status(out bool available, out bool ready)",
			 get_capture_status, source);
	return source;
}

static void capture_destroy_graphics(void *data)
{
	struct pinned_window_capture *source = data;
	if (source->capture)
		source->exports.winrt_capture_free(source->capture);
	os_dlclose(source->module);
	bfree(source);
}

static void capture_destroy(void *data)
{
	obs_queue_task(OBS_TASK_GRAPHICS, capture_destroy_graphics, data, false);
}

static void capture_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(seconds);
	struct pinned_window_capture *source = data;
	if (!obs_source_showing(source->source))
		return;

	obs_enter_graphics();
	if (!source->attempted) {
		source->attempted = true;
		if (window_visible(source))
			source->capture = source->exports.winrt_capture_init_window(source->cursor, source->window, TRUE, TRUE);
	}
	obs_leave_graphics();
}

static void capture_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct pinned_window_capture *source = data;
	if (source->capture && window_visible(source) && source->exports.winrt_capture_active(source->capture))
		source->exports.winrt_capture_render(source->capture);
}

static uint32_t capture_width(void *data)
{
	struct pinned_window_capture *source = data;
	return source->capture ? source->exports.winrt_capture_width(source->capture) : 0;
}

static uint32_t capture_height(void *data)
{
	struct pinned_window_capture *source = data;
	return source->capture ? source->exports.winrt_capture_height(source->capture) : 0;
}

struct obs_source_info suclone_window_capture_info = {
	.id = "suclone_window_capture",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB,
	.get_name = capture_name,
	.create = capture_create,
	.destroy = capture_destroy,
	.video_tick = capture_tick,
	.video_render = capture_render,
	.get_width = capture_width,
	.get_height = capture_height,
	.icon_type = OBS_ICON_TYPE_WINDOW_CAPTURE,
};
