#include <obs-module.h>
#include <util/windows/win-version.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("win-capture", "en-US")

extern struct obs_source_info suclone_window_capture_info;

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Windows Graphics Capture for a selected window";
}

bool obs_module_load(void)
{
	obs_enter_graphics();
	const bool graphics_uses_d3d11 = gs_get_device_type() == GS_DEVICE_DIRECT3D_11;
	obs_leave_graphics();
	if (!graphics_uses_d3d11)
		return false;

	struct win_version_info version;
	const struct win_version_info win1903 = {.major = 10, .minor = 0, .build = 18362, .revis = 0};
	get_win_ver(&version);
	if (win_version_compare(&version, &win1903) >= 0)
		obs_register_source(&suclone_window_capture_info);
	return true;
}
