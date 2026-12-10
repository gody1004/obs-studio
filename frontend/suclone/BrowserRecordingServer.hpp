#pragma once

#include <QLocalServer>

class QLocalSocket;
class RecorderWindow;

class BrowserRecordingServer final : public QLocalServer {
public:
	explicit BrowserRecordingServer(RecorderWindow &window);

	bool open();
	static void notifyExisting(bool showWindow);

private:
	void readRequest(QLocalSocket *socket);

	RecorderWindow &window;
};
