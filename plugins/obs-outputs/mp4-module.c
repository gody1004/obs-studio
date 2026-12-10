#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-outputs", "en-US")

extern struct obs_output_info mp4_output_info;

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Hybrid MP4 recording output";
}

bool obs_module_load(void)
{
	obs_register_output(&mp4_output_info);
	return true;
}
