#pragma once

#include <QObject>
#include <QSize>
#include <QString>

#include <memory>

struct calldata;

class RecordingEngine final : public QObject {
	Q_OBJECT

public:
	explicit RecordingEngine(QObject *parent = nullptr);
	~RecordingEngine() override;

	bool initialize(const QString &configDirectory, QString *error = nullptr);
	bool setBrowserWindow(quintptr handle, bool showCursor, QString *error = nullptr);
	void clearCapture();
	quintptr browserWindow() const;
	bool browserWindowAvailable() const;
	bool browserWindowReady() const;
	bool setBrowserAudio(bool enabled, QString *error = nullptr);
	void submitAudio(const QByteArray &pcm, int rate, int channels);
	bool startRecording(const QString &path, int fps, int maxHeight, QString *error = nullptr);
	void stopRecording();
	bool isRecording() const;
	QSize captureSize() const;

signals:
	void recordingStopped(const QString &path, const QString &error);

private:
	struct State;
	std::unique_ptr<State> state;

	static void outputStopped(void *data, struct calldata *params);
};
