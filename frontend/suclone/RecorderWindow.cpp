#include "RecorderWindow.hpp"
#include "RecordingName.hpp"
#include "SaveChime.hpp"
#include <QUuid>

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <windows.h>
#include <obs.h>

namespace {
constexpr int recordingHotkey = 1;

QLabel *heading(const QString &text, QWidget *parent)
{
	auto *label = new QLabel(text, parent);
	label->setObjectName(QStringLiteral("sectionHeading"));
	return label;
}

QString formatSize(const QSize &size)
{
	return QStringLiteral("%1 × %2").arg(size.width()).arg(size.height());
}

QString titleToolTip(const QString &title)
{
	return title.isEmpty() ? QString() : QStringLiteral("<qt>%1</qt>").arg(title.toHtmlEscaped());
}

QString browserTitle(quintptr handle)
{
	wchar_t title[768]{};
	GetWindowTextW(reinterpret_cast<HWND>(handle), title, int(std::size(title)));
	return QString::fromWCharArray(title);
}

QString newRecordingPath(const QDir &directory)
{
	const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss-zzz"));
	const QString stem = QStringLiteral("수브라우저_") + stamp;
	QString path = directory.filePath(stem + QStringLiteral(".mp4"));
	for (int attempt = 1; QFileInfo::exists(path); ++attempt)
		path = directory.filePath(QStringLiteral("%1-%2.mp4").arg(stem).arg(attempt));
	return path;
}

QJsonObject browserSuccess(const QString &state)
{
	return {{QStringLiteral("ok"), true}, {QStringLiteral("state"), state}};
}

QJsonObject browserFailure(const QString &error)
{
	return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), error}};
}
} // namespace

class CapturePreview final : public QWidget {
public:
	explicit CapturePreview(QWidget *parent) : QWidget(parent)
	{
		setAttribute(Qt::WA_NativeWindow);
		setAttribute(Qt::WA_PaintOnScreen);
		setAttribute(Qt::WA_NoSystemBackground);
		setMinimumSize(380, 220);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		setAccessibleName(QStringLiteral("녹화 미리보기"));
	}

	~CapturePreview() override { detach(); }

	void setActive(bool active)
	{
		requested = active;
		if (active && isVisible())
			attach();
		else
			detach();
	}

	void detach()
	{
		if (!display)
			return;
		obs_display_remove_draw_callback(display, draw, nullptr);
		obs_display_destroy(display);
		display = nullptr;
	}

protected:
	QPaintEngine *paintEngine() const override { return nullptr; }

	void showEvent(QShowEvent *event) override
	{
		QWidget::showEvent(event);
		if (requested)
			attach();
	}

	void resizeEvent(QResizeEvent *event) override
	{
		QWidget::resizeEvent(event);
		if (display) {
			const QSize pixels = pixelSize();
			obs_display_resize(display, pixels.width(), pixels.height());
		}
	}

private:
	QSize pixelSize() const
	{
		return (size() * devicePixelRatioF()).expandedTo(QSize(1, 1));
	}

	void attach()
	{
		if (display)
			return;
		const QSize pixels = pixelSize();
		gs_init_data info{};
		info.window.hwnd = reinterpret_cast<HWND>(winId());
		info.cx = pixels.width();
		info.cy = pixels.height();
		info.format = GS_BGRA;
		info.zsformat = GS_ZS_NONE;
		info.num_backbuffers = 1;
		display = obs_display_create(&info, 0x14100D);
		if (display)
			obs_display_add_draw_callback(display, draw, nullptr);
	}

	static void draw(void *, uint32_t width, uint32_t height)
	{
		obs_video_info video{};
		if (!obs_get_video_info(&video) || !video.base_width || !video.base_height)
			return;

		const double scale = std::min(double(width) / video.base_width, double(height) / video.base_height);
		const int viewWidth = std::max(1, int(std::lround(video.base_width * scale)));
		const int viewHeight = std::max(1, int(std::lround(video.base_height * scale)));
		gs_viewport_push();
		gs_projection_push();
		gs_set_viewport((int(width) - viewWidth) / 2, (int(height) - viewHeight) / 2, viewWidth, viewHeight);
		gs_ortho(0.f, float(video.base_width), 0.f, float(video.base_height), -100.f, 100.f);
		obs_render_main_texture();
		gs_projection_pop();
		gs_viewport_pop();
	}

	obs_display_t *display = nullptr;
	bool requested = false;
};

RecorderWindow::RecorderWindow(const QString &configDirectory)
	: settings(QDir(configDirectory).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat)
{
	buildUi();
	const QString defaultFolder = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
	folder->setText(settings.value(QStringLiteral("folder"), defaultFolder).toString());
	const int storedRate = frameRate->findData(settings.value(QStringLiteral("fps"), 30));
	frameRate->setCurrentIndex(std::max(storedRate, 0));
	const int storedResolution = resolution->findData(settings.value(QStringLiteral("maxHeight"), 1080));
	resolution->setCurrentIndex(std::max(storedResolution, 0));
	cursor->setChecked(settings.value(QStringLiteral("cursor"), true).toBool());
	browserAudio->setChecked(
		settings.value(QStringLiteral("browserAudio"), settings.value(QStringLiteral("desktopAudio"), true)).toBool());

	connect(&engine, &RecordingEngine::recordingStopped, this, &RecorderWindow::recordingStopped);
	connect(&timer, &QTimer::timeout, this, [this] {
		updateClock();
		if (state == State::Recording && !engine.browserWindowAvailable()) {
			stopRecording();
			setStatus(QStringLiteral("녹화 중인 창이 닫혔거나 최소화되어 파일을 저장하고 있습니다."));
		}
	});
	timer.setInterval(250);
	connect(&browserTimer, &QTimer::timeout, this, &RecorderWindow::checkBrowserFrame);
	browserTimer.setInterval(50);
	connect(&windowListTimer, &QTimer::timeout, this, [this] {
		if (isVisible())
			refreshBrowserWindows();
	});
	windowListTimer.setInterval(2000);
	connect(windowBox, &QComboBox::currentIndexChanged, this, &RecorderWindow::applySelectedBrowser);
	connect(cursor, &QCheckBox::toggled, this, &RecorderWindow::applySelectedBrowser);
	connect(record, &QPushButton::clicked, this, &RecorderWindow::toggleRecording);
}

RecorderWindow::~RecorderWindow()
{
	if (hotkeyRegistered)
		UnregisterHotKey(reinterpret_cast<HWND>(winId()), recordingHotkey);
	preview->detach();
}

bool RecorderWindow::initialize(QString *error, bool withWindowPreview)
{
	const QString configDirectory = QFileInfo(settings.fileName()).absolutePath();
	if (!engine.initialize(configDirectory, error))
		return false;
	if (withWindowPreview)
		refreshBrowserWindows(true);
	return true;
}

void RecorderWindow::enableDesktopControls()
{
	const HWND window = reinterpret_cast<HWND>(winId());
	if (!hotkeyRegistered)
		hotkeyRegistered = RegisterHotKey(window, recordingHotkey, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F9);
	shortcut->setVisible(hotkeyRegistered);
}

void RecorderWindow::showRecorder()
{
	refreshBrowserWindows(true);
	windowListTimer.start();
	showNormal();
	raise();
	activateWindow();
	enableDesktopControls();
}

QString RecorderWindow::browserRecordingState(quintptr handle) const
{
	if (!engine.browserWindow() || (handle && engine.browserWindow() != handle))
		return QStringLiteral("idle");
	switch (state) {
	case State::Preparing:
		return QStringLiteral("preparing");
	case State::Recording:
		return QStringLiteral("recording");
	case State::Saving:
		return QStringLiteral("saving");
	case State::Idle:
		return QStringLiteral("idle");
	}
	return QStringLiteral("idle");
}

QJsonObject RecorderWindow::toggleBrowserRecording(quintptr handle, quint32 pid)
{
	if (!isSuBrowserWindow(handle, pid))
		return browserFailure(QStringLiteral("선택한 수브라우저 창을 확인할 수 없습니다."));
	if (state == State::Recording) {
		if (engine.browserWindow() != handle || capturePid != pid)
			return browserFailure(QStringLiteral("다른 수브라우저 창을 녹화 중입니다."));
		stopRecording();
		return browserSuccess(QStringLiteral("saving"));
	}
	return prepareRecording({handle, pid, {}});
}

QJsonObject RecorderWindow::prepareRecording(SuBrowserWindow target)
{
	if (state != State::Idle || QApplication::activeModalWidget())
		return browserFailure(QStringLiteral("수클론이 녹화 준비 또는 저장 작업 중입니다."));

	if (isVisible())
		refreshBrowserWindows();
	QString error;
	if (!selectCapture(target, &error)) {
		restoreAfterBrowser();
		return browserFailure(error);
	}
	const auto match = std::find_if(browsers.cbegin(), browsers.cend(), [&target](const auto &entry) {
		return entry.handle == target.handle && entry.pid == target.pid;
	});
	if (match != browsers.cend()) {
		const QSignalBlocker blocker(windowBox);
		windowBox->setCurrentIndex(int(match - browsers.cbegin()) + 1);
		captureDetails->setToolTip(titleToolTip(match->title));
	}
	state = State::Preparing;
	browserStartup.start();
	browserTimer.start();
	setStatus(QStringLiteral("수브라우저 창을 녹화할 준비를 하고 있습니다."));
	updateControls();
	return browserSuccess(QStringLiteral("preparing"));
}

void RecorderWindow::checkBrowserFrame()
{
	const bool available = engine.browserWindowAvailable();
	const bool ready = available && engine.browserWindowReady();
	if (available && !ready && browserStartup.elapsed() < 4000)
		return;

	browserTimer.stop();
	const auto errorMessage =
		QStringLiteral("수브라우저 창에서 화면을 받지 못했습니다. 창을 표시한 뒤 다시 시도하세요.");
	if (state == State::Idle) {
		if (!ready) {
			clearPreview();
			setStatus(errorMessage, true);
		}
		updateControls();
		return;
	}
	if (state != State::Preparing)
		return;
	state = State::Idle;
	QString error;
	if (ready && startRecording(&error)) {
		emit browserCommandFinished(browserSuccess(QStringLiteral("recording")));
		return;
	}
	if (error.isEmpty())
		error = errorMessage;
	restoreAfterBrowser();
	setStatus(error, true);
	emit browserCommandFinished(browserFailure(error));
}

void RecorderWindow::restoreAfterBrowser()
{
	if (isVisible()) {
		refreshBrowserWindows(true);
	} else {
		clearPreview();
		updateControls();
		QTimer::singleShot(500, this, [this] {
			if (QApplication::quitOnLastWindowClosed() && !isVisible() && state == State::Idle)
				QCoreApplication::quit();
		});
	}
}

void RecorderWindow::buildUi()
{
	setWindowTitle(QStringLiteral("수클론"));
	setMinimumSize(810, 570);
	resize(1060, 700);
	setStyleSheet(QStringLiteral(R"(
QWidget { background: #151821; color: #eef1f7; font-family: "Malgun Gothic", "Segoe UI"; font-size: 13px; }
QLabel { background: transparent; }
QLabel#appTitle { font-size: 27px; font-weight: bold; }
QLabel#sectionHeading { font-size: 14px; font-weight: bold; }
QLabel#clock { font-family: "Consolas"; font-size: 20px; font-weight: bold; color: #dce3ef; }
QLabel#clock[recording="true"] { color: #ff747d; }
QLabel#muted { color: #a9b4c7; }
QLabel#status { color: #bfc9d9; }
QLabel#status[error="true"] { color: #ff9c9f; }
QFrame#panel { background: #1d222e; border: 1px solid #303747; border-radius: 12px; }
QWidget#setup { background: transparent; }
QPushButton, QComboBox, QLineEdit { background: #262c3a; border: 1px solid #3b465b; border-radius: 6px;
                                min-height: 32px; padding: 0 8px; }
QPushButton:hover, QComboBox:hover { background: #323a4c; }
QPushButton:focus, QComboBox:focus, QLineEdit:focus { border-color: #a0b5e5; }
QPushButton:checked { background: #353d52; border-color: #8e9cc4; color: #ffffff; }
QPushButton:disabled, QComboBox:disabled, QCheckBox:disabled, QLineEdit:disabled { color: #8a93a4; }
QPushButton#record { background: #f6656e; border: 1px solid #f6656e; color: #19131a; font-weight: bold;
                   font-size: 16px; min-height: 46px; }
QPushButton#record:hover { background: #ff8690; }
QPushButton#record:disabled { background: #353b48; border-color: #353b48; color: #c0c8d5; }
QComboBox::drop-down { width: 24px; }
QComboBox QAbstractItemView { background: #262c3a; selection-background-color: #495573; color: #f0f3fa; }
QCheckBox { spacing: 7px; }
)"));

	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(22, 18, 22, 16);
	root->setSpacing(13);
	auto *header = new QHBoxLayout();
	auto *icon = new QLabel(this);
	icon->setPixmap(QApplication::windowIcon().pixmap(37, 37));
	auto *title = new QLabel(QStringLiteral("수클론"), this);
	title->setObjectName(QStringLiteral("appTitle"));
	auto *linkRecorder = new QPushButton(QStringLiteral("링크 녹화"), this);
	connect(linkRecorder, &QPushButton::clicked, this, &RecorderWindow::linkRecorderRequested);
	clock = new QLabel(QStringLiteral("00:00:00"), this);
	clock->setObjectName(QStringLiteral("clock"));
	clock->setAccessibleName(QStringLiteral("녹화 시간"));
	header->addWidget(icon);
	header->addSpacing(4);
	header->addWidget(title);
	header->addStretch();
	header->addWidget(linkRecorder);
	header->addSpacing(10);
	header->addWidget(clock);
	root->addLayout(header);

	auto *body = new QHBoxLayout();
	body->setSpacing(16);
	auto *view = new QVBoxLayout();
	view->setSpacing(7);
	view->addWidget(heading(QStringLiteral("미리보기"), this));
	preview = new CapturePreview(this);
	view->addWidget(preview, 1);
	captureDetails = new QLabel(this);
	captureDetails->setObjectName(QStringLiteral("muted"));
	captureDetails->setTextFormat(Qt::PlainText);
	view->addWidget(captureDetails);
	body->addLayout(view, 1);

	auto *panel = new QFrame(this);
	panel->setObjectName(QStringLiteral("panel"));
	panel->setFixedWidth(345);
	auto *panelLayout = new QVBoxLayout(panel);
	panelLayout->setContentsMargins(15, 13, 15, 13);
	panelLayout->setSpacing(8);
	setup = new QWidget(panel);
	setup->setObjectName(QStringLiteral("setup"));
	auto *form = new QVBoxLayout(setup);
	form->setContentsMargins(0, 0, 0, 0);
	form->setSpacing(7);
	form->addWidget(heading(QStringLiteral("수브라우저 창"), setup));
	auto *windowPicker = new QHBoxLayout();
	windowBox = new QComboBox(setup);
	windowBox->setAccessibleName(QStringLiteral("녹화할 수브라우저 창"));
	windowBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	windowBox->setMinimumContentsLength(12);
	windowBox->addItem(QStringLiteral("열린 수브라우저 창 없음"));
	auto *refresh = new QPushButton(QStringLiteral("새로고침"), setup);
	refresh->setAccessibleName(QStringLiteral("수브라우저 창 목록 새로고침"));
	connect(refresh, &QPushButton::clicked, this, [this] { refreshBrowserWindows(true); });
	windowPicker->addWidget(windowBox, 1);
	windowPicker->addWidget(refresh);
	form->addLayout(windowPicker);
	cursor = new QCheckBox(QStringLiteral("마우스 커서 포함"), setup);
	form->addWidget(cursor);
	browserAudio = new QCheckBox(QStringLiteral("선택한 영상 소리만 녹음"), setup);
	browserAudio->setToolTip(QStringLiteral("음소거 상태에서도 영상의 원래 소리를 녹음합니다. 다른 창이나 탭의 소리는 제외됩니다."));
	form->addWidget(browserAudio);

	form->addSpacing(6);
	form->addWidget(heading(QStringLiteral("영상 품질"), setup));
	auto *quality = new QHBoxLayout();
	resolution = new QComboBox(setup);
	resolution->setAccessibleName(QStringLiteral("저장 해상도"));
	resolution->addItem(QStringLiteral("원본 해상도"), 0);
	resolution->addItem(QStringLiteral("1080p 이하"), 1080);
	resolution->addItem(QStringLiteral("720p 이하"), 720);
	frameRate = new QComboBox(setup);
	frameRate->setAccessibleName(QStringLiteral("프레임 속도"));
	frameRate->addItem(QStringLiteral("30 FPS"), 30);
	frameRate->addItem(QStringLiteral("60 FPS"), 60);
	quality->addWidget(resolution, 1);
	quality->addWidget(frameRate, 1);
	form->addLayout(quality);

	form->addSpacing(6);
	form->addWidget(heading(QStringLiteral("저장 위치 · MP4"), setup));
	auto *location = new QHBoxLayout();
	folder = new QLineEdit(setup);
	folder->setAccessibleName(QStringLiteral("저장 위치"));
	folder->setReadOnly(true);
	auto *choose = new QPushButton(QStringLiteral("변경"), setup);
	auto *open = new QPushButton(QStringLiteral("열기"), setup);
	connect(choose, &QPushButton::clicked, this, &RecorderWindow::chooseFolder);
	connect(open, &QPushButton::clicked, this, &RecorderWindow::openFolder);
	location->addWidget(folder, 1);
	location->addWidget(choose);
	location->addWidget(open);
	form->addLayout(location);
	panelLayout->addWidget(setup);
	panelLayout->addStretch();
	record = new QPushButton(QStringLiteral("●  녹화 시작"), panel);
	record->setObjectName(QStringLiteral("record"));
	panelLayout->addWidget(record);
	shortcut = new QLabel(QStringLiteral("시작 / 중지  Ctrl+Shift+F9"), panel);
	shortcut->setObjectName(QStringLiteral("muted"));
	shortcut->setAlignment(Qt::AlignCenter);
	shortcut->hide();
	panelLayout->addWidget(shortcut);
	body->addWidget(panel);
	root->addLayout(body, 1);
	status = new QLabel(this);
	status->setObjectName(QStringLiteral("status"));
	status->setTextFormat(Qt::PlainText);
	status->setWordWrap(true);
	status->setMinimumHeight(18);
	root->addWidget(status);
	updateControls();
}

const SuBrowserWindow *RecorderWindow::selectedBrowser() const
{
	const int index = windowBox->currentIndex() - 1;
	return index >= 0 && index < browsers.size() ? &browsers[index] : nullptr;
}

void RecorderWindow::refreshBrowserWindows(bool recheckSelection)
{
	if (state != State::Idle)
		return;

	const auto available = findSuBrowserWindows();
	const auto *previous = selectedBrowser();
	const quintptr previousHandle = previous ? previous->handle : 0;
	const quint32 previousPid = previous ? previous->pid : 0;
	const bool sameWindows = std::equal(browsers.cbegin(), browsers.cend(), available.cbegin(), available.cend(),
					    [](const auto &left, const auto &right) {
						    return left.handle == right.handle && left.pid == right.pid &&
							   left.title == right.title;
					    });
	if (!sameWindows) {
		int selectedIndex = 0;
		const bool selectOnlyWindow = !previous && browsers.isEmpty() && available.size() == 1;
		QSignalBlocker blocker(windowBox);
		browsers = available;
		windowBox->clear();
		windowBox->addItem(browsers.isEmpty() ? QStringLiteral("열린 수브라우저 창 없음")
						     : QStringLiteral("녹화할 창을 선택하세요"));
		for (const auto &window : browsers) {
			const QString title = window.title.isEmpty() ? QStringLiteral("제목 없는 창") : window.title;
			windowBox->addItem(title);
			windowBox->setItemData(windowBox->count() - 1, titleToolTip(title), Qt::ToolTipRole);
			if (window.handle == previousHandle && window.pid == previousPid)
				selectedIndex = windowBox->count() - 1;
		}
		windowBox->setCurrentIndex(selectOnlyWindow ? 1 : selectedIndex);
	}

	const auto *selected = selectedBrowser();
	if (recheckSelection || (selected ? selected->handle : 0) != previousHandle ||
	    (selected ? selected->pid : 0) != previousPid) {
		applySelectedBrowser();
		return;
	}

	if (engine.browserWindow() && !browserTimer.isActive() && !engine.browserWindowAvailable()) {
		clearPreview();
		captureDetails->setText(QStringLiteral("녹화할 창을 화면에 표시하세요."));
	}
	updateControls();
}

void RecorderWindow::clearPreview()
{
	browserTimer.stop();
	preview->setActive(false);
	engine.clearCapture();
	capturePid = 0;
}

bool RecorderWindow::selectCapture(const SuBrowserWindow &target, QString *error)
{
	if (!isSuBrowserWindow(target.handle, target.pid)) {
		if (error)
			*error = QStringLiteral("선택한 수브라우저 창을 확인할 수 없습니다.");
		return false;
	}

	const bool showCursor = cursor->isChecked();
	if (engine.browserWindow() != target.handle || capturePid != target.pid || captureCursor != showCursor ||
	    !engine.browserWindowAvailable()) {
		clearPreview();
		if (!engine.setBrowserWindow(target.handle, showCursor, error))
			return false;
		capturePid = target.pid;
		captureCursor = showCursor;
	}

	captureDetails->setText(QStringLiteral("수브라우저 창 · %1픽셀").arg(formatSize(engine.captureSize())));
	captureDetails->setToolTip(titleToolTip(target.title));
	preview->setActive(true);
	return true;
}

void RecorderWindow::applySelectedBrowser()
{
	if (state != State::Idle)
		return;
	const auto *window = selectedBrowser();
	if (!window) {
		clearPreview();
		captureDetails->setText(browsers.isEmpty() ? QStringLiteral("수브라우저를 열면 녹화할 창이 표시됩니다.")
							  : QStringLiteral("목록에서 녹화할 창을 선택하세요."));
	} else {
		QString error;
		if (selectCapture(*window, &error)) {
			if (!engine.browserWindowReady()) {
				browserStartup.start();
				browserTimer.start();
			}
		} else {
			clearPreview();
			captureDetails->setText(QStringLiteral("수브라우저 창 미리보기를 열 수 없습니다."));
			setStatus(error, true);
		}
	}
	updateControls();
}

void RecorderWindow::chooseFolder()
{
	const QString choice = QFileDialog::getExistingDirectory(this, QStringLiteral("녹화 저장 위치"), folder->text());
	if (!choice.isEmpty()) {
		folder->setText(QDir::toNativeSeparators(choice));
		folder->setToolTip(QDir::toNativeSeparators(choice));
		settings.setValue(QStringLiteral("folder"), choice);
	}
}

void RecorderWindow::openFolder()
{
	const QString path = folder->text();
	if (path.isEmpty() || !QDir().mkpath(path) || !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
		setStatus(QStringLiteral("저장 폴더를 열 수 없습니다."), true);
}

void RecorderWindow::toggleRecording()
{
	if (state == State::Recording) {
		stopRecording();
	} else if (state == State::Idle) {
		const auto *target = selectedBrowser();
		if (!target)
			return;
		const auto response = prepareRecording(*target);
		if (!response.value(QStringLiteral("ok")).toBool())
			setStatus(response.value(QStringLiteral("error")).toString(), true);
	}
}

bool RecorderWindow::startRecording(QString *startError)
{
	const auto failStart = [&](const QString &reason) {
		if (startError)
			*startError = reason;
		setStatus(reason, true);
		return false;
	};
	if (!isSuBrowserWindow(engine.browserWindow(), capturePid))
		return failStart(QStringLiteral("녹화할 수브라우저 창을 다시 선택하세요."));
	const QString outputFolder = folder->text();
	if (outputFolder.isEmpty() || !QDir().mkpath(outputFolder))
		return failStart(QStringLiteral("저장 폴더를 만들 수 없습니다. 저장 위치를 확인해 주세요."));
	const int fps = frameRate->currentData().toInt();
	const int maxHeight = resolution->currentData().toInt();
	settings.setValue(QStringLiteral("fps"), fps);
	settings.setValue(QStringLiteral("maxHeight"), maxHeight);
	settings.setValue(QStringLiteral("cursor"), cursor->isChecked());
	settings.setValue(QStringLiteral("browserAudio"), browserAudio->isChecked());

	QString error;
	recordingTitle = RecordingName::cleanTitle(browserTitle(engine.browserWindow()));
	const QString path = newRecordingPath(QDir(outputFolder));
	preview->setActive(false);
	const bool started = engine.setBrowserAudio(browserAudio->isChecked(), &error) &&
			     engine.startRecording(path, fps, maxHeight, &error);
	preview->setActive(true);
	if (!started) {
		engine.setBrowserAudio(false);
		return failStart(error.isEmpty() ? QStringLiteral("녹화를 시작할 수 없습니다.") : error);
	}
	state = State::Recording;
	playbackId = QUuid::createUuid().toString(QUuid::WithoutBraces);
	playbackLinked = false;
	audioReceived = false;
	elapsed.start();
	updateClock();
	timer.start();
	setStatus(QStringLiteral("녹화 중 · %1").arg(recordingTitle.isEmpty() ? QFileInfo(path).fileName() : recordingTitle));
	updateControls();
	emit playbackChanged();
	// The browser's fallback capture command temporarily replaces the tab title.
	if (recordingTitle.isEmpty()) {
		QTimer::singleShot(500, this, [this, id = playbackId] {
			if (state == State::Recording && playbackId == id)
				recordingTitle = RecordingName::cleanTitle(browserTitle(engine.browserWindow()));
		});
	}
	QTimer::singleShot(6000, this, [this, id = playbackId] {
		if (state == State::Recording && playbackId == id && !playbackLinked)
			setStatus(QStringLiteral("녹화 중 · 영상 자동 연결 안 됨. 수브라우저에서 재생을 확인하세요."), true);
		else if (acceptsAudio(id) && !audioReceived)
			setStatus(QStringLiteral("녹화 중 · 선택한 영상에서 소리를 받지 못했습니다."), true);
	});
	return true;
}

QJsonObject RecorderWindow::playbackState() const
{
	QJsonObject result{{QStringLiteral("session"), playbackId}};
	result.insert(QStringLiteral("audio"), acceptsAudio(playbackId));
	if (!playbackId.isEmpty())
		result.insert(QStringLiteral("title"), browserTitle(engine.browserWindow()));
	return result;
}

bool RecorderWindow::acceptsAudio(const QString &id) const
{
	return state == State::Recording && !id.isEmpty() && id == playbackId && browserAudio->isChecked();
}

void RecorderWindow::submitAudio(const QString &id, const QByteArray &pcm, int rate, int channels)
{
	if (!acceptsAudio(id))
		return;
	engine.submitAudio(pcm, rate, channels);
	if (!audioReceived) {
		audioReceived = true;
		if (playbackLinked)
			setStatus(QStringLiteral("영상 소리 녹음 중 · 영상이 끝나면 자동 저장"));
	}
}

bool RecorderWindow::handlePlayback(const QString &id, const QString &event, quintptr handle)
{
	if (state != State::Recording || id.isEmpty() || id != playbackId)
		return false;
	if (event == QStringLiteral("match"))
		return handle && handle == engine.browserWindow() && isSuBrowserWindow(handle, capturePid);
	if (event == QStringLiteral("ended")) {
		stopRecording();
	} else if (event == QStringLiteral("linked")) {
		playbackLinked = true;
		setStatus(audioReceived ? QStringLiteral("영상 소리 녹음 중 · 영상이 끝나면 자동 저장")
					: QStringLiteral("녹화 중 · 영상이 끝나면 자동 저장"));
	} else if (event == QStringLiteral("blocked")) {
		playbackLinked = true;
		setStatus(QStringLiteral("녹화 중 · 자동 재생이 차단됐습니다. 영상에서 재생을 눌러 주세요."), true);
	} else {
		return false;
	}
	return true;
}

void RecorderWindow::stopRecording()
{
	if (state != State::Recording)
		return;
	updateClock();
	timer.stop();
	state = State::Saving;
	playbackId.clear();
	emit playbackChanged();
	setStatus(QStringLiteral("녹화 파일을 저장하고 있습니다."));
	updateControls();
	engine.stopRecording();
}

void RecorderWindow::recordingStopped(const QString &outputPath, const QString &error)
{
	if (!playbackId.isEmpty()) {
		playbackId.clear();
		emit playbackChanged();
	}
	timer.stop();
	state = State::Idle;
	engine.setBrowserAudio(false);
	const QString path = error.isEmpty() ? RecordingName::finalize(outputPath, recordingTitle) : outputPath;
	recordingTitle.clear();
	if (error.isEmpty()) {
		SaveChime::play();
		QJsonObject result = browserSuccess(QStringLiteral("idle"));
		result.insert(QStringLiteral("path"), path);
		emit browserCommandFinished(result);
	} else {
		emit browserCommandFinished(browserFailure(error));
	}
	if (closeAfterSaving && error.isEmpty()) {
		close();
		return;
	}
	closeAfterSaving = false;
	restoreAfterBrowser();
	const bool missingAudio = browserAudio->isChecked() && !audioReceived;
	const QString saved = missingAudio ? QStringLiteral("영상 소리 없이 저장됨 · %1") : QStringLiteral("저장 완료 · %1");
	setStatus(error.isEmpty() ? saved.arg(QFileInfo(path).fileName()) : error, !error.isEmpty() || missingAudio);
	updateControls();
}

void RecorderWindow::updateControls()
{
	const bool idle = state == State::Idle;
	setup->setEnabled(idle);
	windowBox->setEnabled(idle && !browsers.isEmpty());
	record->setEnabled(state == State::Recording || (idle && selectedBrowser()));
	record->setText(state == State::Recording ? QStringLiteral("■  녹화 중지")
			: state == State::Saving ? QStringLiteral("저장 중…")
			: state == State::Preparing ? QStringLiteral("준비 중…")
						    : QStringLiteral("●  녹화 시작"));
	clock->setProperty("recording", state == State::Recording);
	clock->style()->unpolish(clock);
	clock->style()->polish(clock);
}

void RecorderWindow::updateClock()
{
	if (!elapsed.isValid())
		return;
	const qint64 seconds = elapsed.elapsed() / 1000;
	clock->setText(QStringLiteral("%1:%2:%3")
			       .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
			       .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
			       .arg(seconds % 60, 2, 10, QLatin1Char('0')));
}

void RecorderWindow::setStatus(const QString &text, bool error)
{
	status->setText(text);
	status->setProperty("error", error);
	status->style()->unpolish(status);
	status->style()->polish(status);
}

void RecorderWindow::closeEvent(QCloseEvent *event)
{
	if (state == State::Preparing) {
		browserTimer.stop();
		state = State::Idle;
		emit browserCommandFinished(browserFailure(QStringLiteral("수클론 창을 닫아 녹화 준비를 취소했습니다.")));
	}
	if (state != State::Idle) {
		closeAfterSaving = true;
		event->ignore();
		stopRecording();
		return;
	}
	windowListTimer.stop();
	clearPreview();
	event->accept();
}

bool RecorderWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
	if (hotkeyRegistered && eventType == "windows_generic_MSG") {
		const auto *event = static_cast<MSG *>(message);
		if (event->message == WM_HOTKEY && event->wParam == recordingHotkey) {
			toggleRecording();
			*result = 0;
			return true;
		}
	}
	return QWidget::nativeEvent(eventType, message, result);
}
