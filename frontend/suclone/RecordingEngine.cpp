#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RecordingEngine.hpp"

#include <obs.hpp>
#include <util/platform.h>
#include <graphics/vec2.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMetaObject>
#include <QThread>

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <utility>

namespace {

constexpr char windowSource[] = "suclone_window_capture";
constexpr char browserAudioSource[] = "suclone_video_audio";
constexpr char audioEncoder[] = "ffmpeg_aac";
constexpr char recordingOutput[] = "mp4_output";
constexpr int minimumCaptureSide = 64;
constexpr uint32_t browserAudioChannel = 1;

struct WindowTarget {
	quintptr handle = 0;
	DWORD pid = 0;
	DWORD thread = 0;
};

bool fail(QString *error, const QString &message)
{
	if (error)
		*error = message;
	return false;
}

QSize windowClientSize(HWND handle)
{
	RECT bounds{};
	if (!GetClientRect(handle, &bounds))
		return {};
	return {static_cast<int>(bounds.right - bounds.left), static_cast<int>(bounds.bottom - bounds.top)};
}

void writeTargetSettings(obs_data_t *settings, const WindowTarget &target)
{
	obs_data_set_int(settings, "hwnd", static_cast<long long>(target.handle));
	obs_data_set_int(settings, "pid", target.pid);
	obs_data_set_int(settings, "thread_id", target.thread);
}

bool getWindowStatus(obs_source_t *source, const char *field)
{
	if (!source)
		return false;

	calldata_t data = {};
	const bool called = proc_handler_call(obs_source_get_proc_handler(source), "get_capture_status", &data);
	const bool flag = called && calldata_bool(&data, field);
	calldata_free(&data);
	return flag;
}

bool loadModule(const QDir &runtimeDir, const QString &name)
{
	const QString modulePath = runtimeDir.filePath(QStringLiteral("core/") + name);
	const QByteArray dll = QDir(modulePath).filePath(name + QStringLiteral(".dll")).toUtf8();
	const QByteArray data = QDir(modulePath).filePath(QStringLiteral("data")).toUtf8();
	obs_module_t *module = nullptr;
	return obs_open_module(&module, dll.constData(), data.constData()) == MODULE_SUCCESS &&
	       obs_init_module(module);
}

void dispatchUiTask(obs_task_t task, void *param, bool wait)
{
	auto *app = QCoreApplication::instance();
	const auto connection = wait && QThread::currentThread() != app->thread() ? Qt::BlockingQueuedConnection
									   : Qt::AutoConnection;
	QMetaObject::invokeMethod(app, [task, param] {
		if (obs_initialized())
			task(param);
	}, connection);
}

int resetVideo(const QSize &base, int fps, int maxHeight)
{
	QSize scaled = base;
	if (maxHeight > 0) {
		const QSize landscape(maxHeight * 16 / 9, maxHeight);
		const QSize limit = base.width() >= base.height() ? landscape : landscape.transposed();
		if (base.width() > limit.width() || base.height() > limit.height())
			scaled.scale(limit, Qt::KeepAspectRatio);
	}

	obs_video_info info = {};
	info.graphics_module = "libobs-d3d11";
	info.fps_num = static_cast<uint32_t>(fps);
	info.fps_den = 1;
	info.base_width = static_cast<uint32_t>(base.width());
	info.base_height = static_cast<uint32_t>(base.height());
	// NV12 requires even dimensions, and libobs aligns the output width to four pixels.
	info.output_width = static_cast<uint32_t>(std::max(4, scaled.width() & ~3));
	info.output_height = static_cast<uint32_t>(std::max(2, scaled.height() & ~1));
	info.output_format = VIDEO_FORMAT_NV12;
	info.gpu_conversion = true;
	info.colorspace = VIDEO_CS_709;
	info.range = VIDEO_RANGE_PARTIAL;
	info.scale_type = OBS_SCALE_BICUBIC;
	return obs_reset_video(&info);
}

bool encoderAvailable(const char *encoderId)
{
	const char *registeredId = nullptr;
	for (size_t index = 0; obs_enum_encoder_types(index, &registeredId); ++index) {
		if (std::strcmp(encoderId, registeredId) == 0)
			return true;
	}
	return false;
}

OBSEncoderAutoRelease makeVideoEncoder(const char *encoderId)
{
	OBSDataAutoRelease settings = obs_data_create();
	if (std::strcmp(encoderId, "obs_x264") == 0) {
		obs_data_set_string(settings, "rate_control", "CRF");
		obs_data_set_int(settings, "crf", 21);
		obs_data_set_string(settings, "preset", "veryfast");
	} else {
		obs_data_set_string(settings, "rate_control", "CQP");
		obs_data_set_int(settings, "cqp", 21);
	}
	obs_data_set_string(settings, "profile", "high");
	obs_data_set_int(settings, "keyint_sec", 2);
	return obs_video_encoder_create(encoderId, "SuClone video", settings, nullptr);
}

void clearAudio()
{
	obs_set_output_source(browserAudioChannel, nullptr);
}

void registerVideoAudio()
{
	obs_source_info info{};
	info.id = browserAudioSource;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_AUDIO;
	info.get_name = [](void *) { return "SuClone video audio"; };
	info.create = [](obs_data_t *, obs_source_t *source) -> void * { return source; };
	info.destroy = [](void *) {};
	obs_register_source(&info);
}

bool attachBrowserAudio()
{
	if (!(obs_get_source_output_flags(browserAudioSource) & OBS_SOURCE_AUDIO))
		return false;

	OBSSourceAutoRelease source = obs_source_create_private(browserAudioSource, "SuClone video audio", nullptr);
	if (!source)
		return false;
	obs_source_set_audio_mixers(source, 1);
	obs_set_output_source(browserAudioChannel, source);
	return true;
}

} // namespace

struct RecordingEngine::State {
	OBSSceneAutoRelease scene;
	OBSSourceAutoRelease window;
	OBSOutputAutoRelease output;
	WindowTarget windowTarget;
	QSize captureSize;
	QString path;
	int fps = 30;
	int maxHeight = 0;
	bool started = false;
	bool ready = false;
	bool browserAudio = true;
	uint64_t nextAudioTime = 0;
	bool stopping = false;
};

RecordingEngine::RecordingEngine(QObject *parent) : QObject(parent), state(std::make_unique<State>()) {}

RecordingEngine::~RecordingEngine()
{
	if (!state->started)
		return;

	if (state->output) {
		signal_handler_disconnect(obs_output_get_signal_handler(state->output), "stop", outputStopped, this);
		if (obs_output_active(state->output))
			obs_output_force_stop(state->output);
		state->output = nullptr;
	}
	clearAudio();
	obs_set_output_source(0, nullptr);
	state->scene = nullptr;
	state->window = nullptr;
	obs_shutdown();
}

bool RecordingEngine::initialize(const QString &configDirectory, QString *error)
{
	if (state->ready)
		return true;
	if (state->started)
		return fail(error, tr("녹화 엔진을 다시 초기화하려면 수클론을 재실행하세요."));

	const QDir bin(QCoreApplication::applicationDirPath());
	const QDir runtimeDir(QDir::cleanPath(bin.filePath(QStringLiteral("../.."))));
	const QString configPath = QDir(configDirectory).absolutePath();
	if (configDirectory.isEmpty() || !QDir().mkpath(configPath))
		return fail(error, tr("수클론 설정 폴더를 만들 수 없습니다."));

	// libobs resolves Windows core assets relative to bin/64bit.
	if (!QDir::setCurrent(bin.absolutePath()))
		return fail(error, tr("수클론 실행 폴더를 열 수 없습니다."));

	const QByteArray config = configPath.toUtf8();
	const QByteArray language = QLocale::system().name().replace(QLatin1Char('_'), QLatin1Char('-')).toUtf8();
	if (!obs_startup(language.constData(), config.constData(), nullptr))
		return fail(error, tr("녹화 엔진을 시작할 수 없습니다."));
	state->started = true;
	obs_set_ui_task_handler(dispatchUiTask);
	OBSDataAutoRelease privateData = obs_get_private_data();
	obs_data_set_bool(privateData, "AbsoluteCoordinates", true);

	const obs_audio_info audio = {48000, SPEAKERS_STEREO};
	if (!obs_reset_audio(&audio))
		return fail(error, tr("오디오 초기화에 실패했습니다."));
	const QSize initialSize(1280, 720);
	const int videoCode = resetVideo(initialSize, state->fps, state->maxHeight);
	if (videoCode != OBS_VIDEO_SUCCESS)
		return fail(error, tr("Direct3D 화면 캡처 초기화에 실패했습니다. 코드 %1").arg(videoCode));

	registerVideoAudio();
	for (const auto &name : {QStringLiteral("win-capture"),
				 QStringLiteral("obs-x264"), QStringLiteral("obs-ffmpeg"), QStringLiteral("obs-outputs")}) {
		if (!loadModule(runtimeDir, name))
			return fail(error, tr("녹화 모듈 %1을 불러올 수 없습니다.").arg(name));
	}

	for (const auto &name : {QStringLiteral("obs-nvenc"), QStringLiteral("obs-qsv11")}) {
		if (runtimeDir.exists(QStringLiteral("core/%1/%1.dll").arg(name)))
			loadModule(runtimeDir, name);
	}
	obs_post_load_modules();
	state->captureSize = initialSize;
	state->ready = true;
	return true;
}

bool RecordingEngine::setBrowserWindow(quintptr handle, bool showCursor, QString *error)
{
	if (!state->ready || isRecording())
		return fail(error, tr("지금은 녹화할 창을 바꿀 수 없습니다."));
	if (!(obs_get_source_output_flags(windowSource) & OBS_SOURCE_VIDEO))
		return fail(error, tr("현재 Windows에서 창 캡처를 사용할 수 없습니다."));

	const auto hwnd = reinterpret_cast<HWND>(handle);
	WindowTarget target;
	target.handle = handle;
	target.thread = GetWindowThreadProcessId(hwnd, &target.pid);
	if (!target.thread || !target.pid || target.pid == GetCurrentProcessId() || GetAncestor(hwnd, GA_ROOT) != hwnd ||
	    !IsWindowVisible(hwnd) || IsIconic(hwnd))
		return fail(error, tr("녹화할 브라우저 창을 찾을 수 없습니다. 창을 연 상태에서 다시 선택하세요."));

	const QSize size = windowClientSize(hwnd);
	if (size.width() < minimumCaptureSide || size.height() < minimumCaptureSide)
		return fail(error, tr("녹화할 브라우저 창이 너무 작습니다."));

	OBSDataAutoRelease settings = obs_data_create();
	writeTargetSettings(settings, target);
	obs_data_set_bool(settings, "cursor", showCursor);
	OBSSourceAutoRelease source = obs_source_create_private(windowSource, "SuClone browser window", settings);
	OBSSceneAutoRelease scene = obs_scene_create_private("SuClone browser scene");
	if (!source || !scene || !getWindowStatus(source, "available"))
		return fail(error, tr("선택한 창의 Windows 화면 캡처를 시작할 수 없습니다."));

	obs_sceneitem_t *item = obs_scene_add(scene, source);
	if (!item)
		return fail(error, tr("브라우저 창 캡처 소스를 설정할 수 없습니다."));
	struct vec2 bounds;
	vec2_set(&bounds, static_cast<float>(size.width()), static_cast<float>(size.height()));
	obs_sceneitem_set_bounds(item, &bounds);
	obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
	obs_sceneitem_set_bounds_alignment(item, 0);
	obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);

	if (state->captureSize != size) {
		const int code = resetVideo(size, state->fps, state->maxHeight);
		if (code != OBS_VIDEO_SUCCESS)
			return fail(error, tr("브라우저 녹화 크기를 적용하지 못했습니다. 코드 %1").arg(code));
	}

	obs_set_output_source(0, obs_scene_get_source(scene));
	state->scene = std::move(scene);
	state->window = std::move(source);
	state->windowTarget = target;
	state->captureSize = size;
	return true;
}

void RecordingEngine::clearCapture()
{
	if (!state->ready || isRecording())
		return;
	obs_set_output_source(0, nullptr);
	state->scene = nullptr;
	state->window = nullptr;
	state->windowTarget = {};
}

quintptr RecordingEngine::browserWindow() const
{
	return state->windowTarget.handle;
}

bool RecordingEngine::browserWindowAvailable() const
{
	return getWindowStatus(state->window, "available");
}

bool RecordingEngine::browserWindowReady() const
{
	return getWindowStatus(state->window, "ready");
}

bool RecordingEngine::setBrowserAudio(bool enabled, QString *error)
{
	if (!state->ready || isRecording())
		return fail(error, tr("녹화가 끝난 뒤 오디오를 바꿀 수 있습니다."));
	state->browserAudio = enabled;
	return true;
}

void RecordingEngine::submitAudio(const QByteArray &pcm, int rate, int channels)
{
	if (!state->browserAudio || !state->output || state->stopping)
		return;
	OBSSourceAutoRelease source = obs_get_output_source(browserAudioChannel);
	if (!source)
		return;
	obs_source_audio audio{};
	audio.samples_per_sec = uint32_t(rate);
	audio.speakers = channels == 1 ? SPEAKERS_MONO : SPEAKERS_STEREO;
	audio.format = AUDIO_FORMAT_16BIT;
	audio.data[0] = reinterpret_cast<const uint8_t *>(pcm.constData());
	audio.frames = uint32_t(pcm.size() / (channels * 2));
	// Preserve sample spacing across IPC jitter, resync after stalls and pauses.
	const uint64_t duration = uint64_t(audio.frames) * 1000000000ULL / audio.samples_per_sec;
	const uint64_t start = os_gettime_ns() - duration;
	auto &next = state->nextAudioTime;
	if (!next || start > next + 100000000ULL || next > start + 100000000ULL)
		next = start;
	audio.timestamp = next;
	next += duration;
	obs_source_output_audio(source, &audio);
}

bool RecordingEngine::startRecording(const QString &path, int fps, int maxHeight, QString *error)
{
	if (!state->ready || !state->window)
		return fail(error, tr("녹화할 수브라우저 창을 선택하세요."));
	if (isRecording())
		return fail(error, tr("녹화가 이미 진행 중입니다."));
	if (fps < 1 || fps > 120 || maxHeight < 0 || maxHeight > 8192 || (maxHeight > 0 && maxHeight < 64))
		return fail(error, tr("녹화 해상도 또는 프레임 설정을 확인하세요."));
	if (!browserWindowReady())
		return fail(error, tr("브라우저 창의 첫 화면을 받지 못했습니다. 창이 열려 있는지 확인하세요."));

	const QFileInfo file(path);
	if (path.isEmpty() || file.suffix().compare(QStringLiteral("mp4"), Qt::CaseInsensitive) != 0)
		return fail(error, tr("녹화 파일 이름에 .mp4 확장자를 사용하세요."));
	if (file.exists())
		return fail(error, tr("같은 이름의 녹화 파일이 이미 있습니다."));
	if (!file.dir().exists())
		return fail(error, tr("녹화 저장 폴더를 열 수 없습니다."));

	if (state->fps != fps || state->maxHeight != maxHeight) {
		const int code = resetVideo(state->captureSize, fps, maxHeight);
		if (code != OBS_VIDEO_SUCCESS)
			return fail(error, tr("녹화 해상도 또는 프레임 설정을 적용하지 못했습니다. 코드 %1").arg(code));
		state->fps = fps;
		state->maxHeight = maxHeight;
	}

	state->nextAudioTime = 0;
	if (state->browserAudio && !attachBrowserAudio()) {
		clearAudio();
		return fail(error, tr("영상 소리 녹음을 초기화할 수 없습니다."));
	}

	// The Hybrid MP4 output requires an AAC track even when browser sound is off.
	OBSDataAutoRelease audioSettings = obs_data_create();
	obs_data_set_int(audioSettings, "bitrate", 192);
	OBSEncoderAutoRelease audio = obs_audio_encoder_create(audioEncoder, "SuClone audio", audioSettings, 0, nullptr);
	if (!audio) {
		clearAudio();
		return fail(error, tr("AAC 녹화 오디오 인코더를 만들 수 없습니다."));
	}
	obs_encoder_set_audio(audio, obs_get_audio());

	state->path = file.absoluteFilePath();
	const QByteArray encodedPath = state->path.toUtf8();
	OBSDataAutoRelease outputSettings = obs_data_create();
	obs_data_set_string(outputSettings, "path", encodedPath.constData());
	obs_data_set_bool(outputSettings, "allow_overwrite", false);

	QString startError;
	for (const char *id : {"obs_nvenc_h264_tex", "obs_qsv11_v2", "h264_texture_amf", "obs_x264"}) {
		if (!encoderAvailable(id))
			continue;
		OBSEncoderAutoRelease video = makeVideoEncoder(id);
		OBSOutputAutoRelease output = obs_output_create(recordingOutput, "SuClone recording", outputSettings, nullptr);
		if (!output || !video)
			continue;
		obs_encoder_set_video(video, obs_get_video());
		obs_output_set_video_encoder(output, video);
		obs_output_set_audio_encoder(output, audio, 0);
		signal_handler_t *handler = obs_output_get_signal_handler(output);
		signal_handler_connect(handler, "stop", outputStopped, this);

		state->output = std::move(output);
		if (obs_output_start(state->output))
			return true;

		const auto detail = QString::fromUtf8(obs_output_get_last_error(state->output));
		if (!detail.isEmpty())
			startError = detail;
		signal_handler_disconnect(handler, "stop", outputStopped, this);
		state->output = nullptr;
		if (QFileInfo::exists(state->path))
			break;
	}

	clearAudio();
	state->path.clear();
	return fail(error, startError.isEmpty() ? tr("녹화를 시작할 수 없습니다. 저장 폴더와 디스크 공간을 확인하세요.")
					       : tr("녹화를 시작할 수 없습니다. %1").arg(startError));
}

void RecordingEngine::stopRecording()
{
	if (!state->output || state->stopping)
		return;
	state->stopping = true;
	obs_output_stop(state->output);
}

bool RecordingEngine::isRecording() const
{
	return state->output.Get() != nullptr;
}

QSize RecordingEngine::captureSize() const
{
	return state->captureSize;
}

void RecordingEngine::outputStopped(void *data, struct calldata *params)
{
	auto *self = static_cast<RecordingEngine *>(data);
	auto *output = static_cast<obs_output_t *>(calldata_ptr(params, "output"));
	const int code = static_cast<int>(calldata_int(params, "code"));
	const QString detail = QString::fromUtf8(calldata_string(params, "last_error"));

	QMetaObject::invokeMethod(self, [self, output, code, detail] {
		auto &state = *self->state;
		if (!output || state.output.Get() != output)
			return;

		QString error;
		if (code != OBS_OUTPUT_SUCCESS)
			error = detail.isEmpty() ? tr("녹화가 정상적으로 끝나지 않았습니다. 코드 %1").arg(code)
						 : tr("녹화가 정상적으로 끝나지 않았습니다. %1").arg(detail);
		const int frameCount = obs_output_get_total_frames(output);

		signal_handler_disconnect(obs_output_get_signal_handler(output), "stop", outputStopped, self);
		const QString path = state.path;
		state.output = nullptr;
		state.path.clear();
		state.stopping = false;
		clearAudio();
		if (error.isEmpty() && (frameCount == 0 || QFileInfo(path).size() == 0))
			error = tr("저장할 화면 프레임이 없습니다. 잠시 기다린 뒤 다시 녹화하세요.");
		emit self->recordingStopped(path, error);
	}, Qt::QueuedConnection);
}
