#pragma once

#include "RecordingEngine.hpp"
#include "SuBrowser.hpp"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QSettings>
#include <QTimer>
#include <QWidget>

class CapturePreview;
class QCheckBox;
class QCloseEvent;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

class RecorderWindow final : public QWidget {
	Q_OBJECT

public:
	explicit RecorderWindow(const QString &configDirectory);
	~RecorderWindow() override;

	bool initialize(QString *error, bool withWindowPreview = true);
	void enableDesktopControls();
	void showRecorder();
	QJsonObject toggleBrowserRecording(quintptr handle, quint32 pid);
	QString browserRecordingState(quintptr handle) const;
	QJsonObject playbackState() const;
	bool acceptsAudio(const QString &id) const;
	void submitAudio(const QString &id, const QByteArray &pcm, int rate, int channels);
	bool handlePlayback(const QString &id, const QString &event, quintptr handle = 0);

signals:
	void playbackChanged();
	void browserCommandFinished(const QJsonObject &response);
	void linkRecorderRequested();

protected:
	void closeEvent(QCloseEvent *event) override;
	bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;

private:
	enum class State { Idle, Preparing, Recording, Saving };

	void buildUi();
	void refreshBrowserWindows(bool recheckSelection = false);
	void chooseFolder();
	void openFolder();
	void applySelectedBrowser();
	bool selectCapture(const SuBrowserWindow &target, QString *error);
	QJsonObject prepareRecording(SuBrowserWindow target);
	void clearPreview();
	void toggleRecording();
	bool startRecording(QString *error = nullptr);
	void stopRecording();
	void recordingStopped(const QString &path, const QString &error);
	void checkBrowserFrame();
	void restoreAfterBrowser();
	void updateControls();
	void updateClock();
	void setStatus(const QString &text, bool error = false);
	const SuBrowserWindow *selectedBrowser() const;

	QSettings settings;
	RecordingEngine engine;
	QVector<SuBrowserWindow> browsers;
	QElapsedTimer elapsed;
	QElapsedTimer browserStartup;
	QTimer timer;
	QTimer browserTimer;
	QTimer windowListTimer;
	State state = State::Idle;
	QString playbackId;
	QString recordingTitle;
	bool playbackLinked = false;
	bool audioReceived = false;
	quint32 capturePid = 0;
	bool captureCursor = false;
	bool closeAfterSaving = false;
	bool hotkeyRegistered = false;

	CapturePreview *preview = nullptr;
	QWidget *setup = nullptr;
	QComboBox *windowBox = nullptr;
	QComboBox *frameRate = nullptr;
	QComboBox *resolution = nullptr;
	QCheckBox *cursor = nullptr;
	QCheckBox *browserAudio = nullptr;
	QLineEdit *folder = nullptr;
	QLabel *captureDetails = nullptr;
	QLabel *status = nullptr;
	QLabel *clock = nullptr;
	QLabel *shortcut = nullptr;
	QPushButton *record = nullptr;
};
