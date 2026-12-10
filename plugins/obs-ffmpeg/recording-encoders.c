#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-ffmpeg", "en-US")

extern struct obs_encoder_info aac_encoder_info;

#ifdef _M_X64
extern void amf_load(void);
extern void amf_unload(void);
#endif

MODULE_EXPORT const char *obs_module_description(void)
{
	return "AAC and AMD AMF recording encoders";
}

bool obs_module_load(void)
{
	obs_register_encoder(&aac_encoder_info);
#ifdef _M_X64
	amf_load();
#endif
	return true;
}

#ifdef _M_X64
void obs_module_unload(void)
{
	amf_unload();
}
#endif
