#include "BrowserRecordingServer.hpp"
#include "RecorderWindow.hpp"
#include "SuBrowser.hpp"

#include <QJsonDocument>
#include <QLocalSocket>
#include <QTimer>
#include <QtEndian>

#include <limits>

namespace {
const auto recordingPipeName = QStringLiteral("SuClone.Recorder.v1");
constexpr qint64 requestLimit = 4096;

QJsonObject failure(const QString &message)
{
	return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), message}};
}

void respond(QLocalSocket *socket, const QJsonObject &response)
{
	if (socket->state() != QLocalSocket::ConnectedState)
		return;
	socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
	socket->disconnectFromServer();
}

} // namespace

BrowserRecordingServer::BrowserRecordingServer(RecorderWindow &recorder) : window(recorder)
{
	connect(this, &QLocalServer::newConnection, this, [this] {
		while (auto *socket = nextPendingConnection()) {
			socket->setReadBufferSize(requestLimit + 1);
			connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
			connect(socket, &QLocalSocket::readyRead, this, [this, socket] { readRequest(socket); });
			QTimer::singleShot(15000, socket, [socket] {
				if (socket->property("watching").toBool())
					return;
				respond(socket, failure(QStringLiteral("수클론이 녹화 요청을 마치지 못했습니다.")));
			});
			readRequest(socket);
		}
	});
}

bool BrowserRecordingServer::open()
{
	setSocketOptions(QLocalServer::UserAccessOption);
	return listen(recordingPipeName);
}

void BrowserRecordingServer::notifyExisting(bool showWindow)
{
	if (!showWindow)
		return;
	QLocalSocket socket;
	socket.connectToServer(recordingPipeName);
	if (socket.waitForConnected(750)) {
		socket.write("{\"action\":\"show\"}\n");
		socket.flush();
		socket.waitForBytesWritten(750);
	}
}

void BrowserRecordingServer::readRequest(QLocalSocket *socket)
{
	if (!socket->canReadLine() && socket->bytesAvailable() >= requestLimit) {
		respond(socket, failure(QStringLiteral("녹화 요청이 너무 깁니다.")));
		return;
	}
	if (!socket->canReadLine())
		return;
	socket->disconnect(this);
	const auto request = QJsonDocument::fromJson(socket->readLine()).object();
	const QString action = request.value(QStringLiteral("action")).toString();
	if (action == QStringLiteral("audio")) {
		const auto id = request.value(QStringLiteral("session")).toString();
		if (!window.acceptsAudio(id)) {
			socket->abort();
			return;
		}
		socket->setProperty("watching", true);
		socket->setReadBufferSize(128 * 1024);
		connect(&window, &RecorderWindow::playbackChanged, socket, [socket] { socket->abort(); });
		// Little-endian byte count, sample rate, channel count, then interleaved signed PCM16.
		auto drain = [this, socket, id] {
			while (socket->bytesAvailable() >= 12) {
				const auto header = socket->peek(12);
				const auto size = qFromLittleEndian<quint32>(header.constData());
				const auto rate = qFromLittleEndian<quint32>(header.constData() + 4);
				const auto channels = qFromLittleEndian<quint32>(header.constData() + 8);
				if (!window.acceptsAudio(id) || !size || size > 32768 || rate < 8000 || rate > 192000 ||
				    (channels != 1 && channels != 2) || size % (channels * 2)) {
					socket->abort();
					return;
				}
				if (socket->bytesAvailable() < 12 + size)
					return;
				socket->skip(12);
				window.submitAudio(id, socket->read(size), int(rate), int(channels));
			}
		};
		connect(socket, &QLocalSocket::readyRead, socket, drain);
		drain();
		return;
	}
	if (action == QStringLiteral("watch")) {
		socket->setProperty("watching", true);
		auto publish = [this, socket] {
			if (socket->state() == QLocalSocket::ConnectedState)
				socket->write(QJsonDocument(window.playbackState()).toJson(QJsonDocument::Compact) + '\n');
		};
		connect(&window, &RecorderWindow::playbackChanged, socket, publish);
		publish();
		return;
	}
	if (action == QStringLiteral("playback")) {
		const auto id = request.value(QStringLiteral("session")).toString();
		const auto event = request.value(QStringLiteral("event")).toString();
		const auto handle = request.value(QStringLiteral("hwnd")).toString().toULongLong();
		respond(socket, {{QStringLiteral("ok"), window.handlePlayback(id, event, quintptr(handle))}});
		return;
	}
	if (action == QStringLiteral("show")) {
		window.showRecorder();
		respond(socket, {{QStringLiteral("ok"), true}});
		return;
	}
	if (action != QStringLiteral("toggle") && action != QStringLiteral("status")) {
		respond(socket, failure(QStringLiteral("알 수 없는 녹화 요청입니다.")));
		return;
	}
	if (action == QStringLiteral("status") && !request.contains(QStringLiteral("hwnd"))) {
		respond(socket, {{QStringLiteral("ok"), true},
				 {QStringLiteral("state"), window.browserRecordingState(0)}});
		return;
	}
	const QString number = request.value(QStringLiteral("hwnd")).toString();
	bool validNumber = false;
	const auto handle = number.toULongLong(&validNumber);
	const auto pid = request.value(QStringLiteral("pid")).toInteger();
	if (!validNumber || number != QString::number(handle) || handle > std::numeric_limits<quintptr>::max() ||
	    pid <= 0 || pid > std::numeric_limits<quint32>::max() || !isSuBrowserWindow(quintptr(handle), quint32(pid))) {
		respond(socket, failure(QStringLiteral("선택한 수브라우저 창을 확인할 수 없습니다.")));
		return;
	}
	if (action == QStringLiteral("status")) {
		respond(socket, {{QStringLiteral("ok"), true},
				 {QStringLiteral("state"), window.browserRecordingState(quintptr(handle))}});
		return;
	}
	const QJsonObject result = window.toggleBrowserRecording(quintptr(handle), quint32(pid));
	const QString state = result.value(QStringLiteral("state")).toString();
	if (result.value(QStringLiteral("ok")).toBool() &&
	    (state == QStringLiteral("preparing") || state == QStringLiteral("saving"))) {
		connect(&window, &RecorderWindow::browserCommandFinished, socket,
			[socket](const QJsonObject &response) { respond(socket, response); },
			Qt::SingleShotConnection);
	} else {
		respond(socket, result);
	}
}
