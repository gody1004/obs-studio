#include "HeadlessLinkCapture.hpp"
#include "HeadlessLinkCaptureScript.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>

#include <functional>
#include <utility>

#ifdef Q_OS_WIN
#include <Windows.h>
#endif

namespace {
constexpr qsizetype maxMessageBytes = 16 * 1024 * 1024;
constexpr qint64 maxRecordingBytes = qint64(16) * 1024 * 1024 * 1024;
constexpr qint64 maxRecordingMs = qint64(8) * 60 * 60 * 1000;
constexpr auto worldName = "SuCloneLinkCapture";

class DevToolsSocket {
public:
	DevToolsSocket(QObject *context, std::function<void()> ready, std::function<void()> failed,
		       std::function<void(const QJsonObject &)> message)
		: ready(std::move(ready)), failed(std::move(failed)), message(std::move(message))
	{
		QObject::connect(&socket, &QTcpSocket::connected, context, [this] { handshake(); });
		QObject::connect(&socket, &QTcpSocket::readyRead, context, [this] { read(); });
		QObject::connect(&socket, &QTcpSocket::disconnected, context, [this] { fail(); });
		QObject::connect(&socket, &QTcpSocket::errorOccurred, context, [this] { fail(); });
	}

	void open(quint16 localPort, const QByteArray &webSocketPath)
	{
		close();
		active = true;
		port = localPort;
		path = webSocketPath;
		socket.connectToHost(QHostAddress::LocalHost, port);
	}

	void close()
	{
		active = false;
		upgraded = false;
		fragmenting = false;
		buffer.clear();
		fragments.clear();
		socket.abort();
	}

	bool connected() const { return active && upgraded; }

	void send(const QJsonObject &object)
	{
		if (connected())
			sendFrame(1, QJsonDocument(object).toJson(QJsonDocument::Compact));
	}

private:
	void fail()
	{
		if (!active)
			return;
		close();
		failed();
	}

	void handshake()
	{
		const QByteArray key = QUuid::createUuid().toRfc4122().toBase64();
		accept = QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
						 QCryptographicHash::Sha1)
				 .toBase64();
		socket.write("GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(port) +
			     "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13"
			     "\r\nSec-WebSocket-Key: " +
			     key + "\r\n\r\n");
	}

	bool finishHandshake()
	{
		const auto end = buffer.indexOf("\r\n\r\n");
		if (end < 0) {
			if (buffer.size() > 8192)
				fail();
			return false;
		}
		const auto headers = buffer.left(end).split('\n');
		bool valid = false;
		for (const QByteArray &line : headers) {
			const auto colon = line.indexOf(':');
			if (colon >= 0 && line.left(colon).trimmed().toLower() == "sec-websocket-accept")
				valid = line.mid(colon + 1).trimmed() == accept;
		}
		if (headers.isEmpty() || !headers.first().startsWith("HTTP/1.1 101 ") || !valid) {
			fail();
			return false;
		}
		buffer.remove(0, end + 4);
		upgraded = true;
		ready();
		return active;
	}

	void sendFrame(int opcode, QByteArray payload)
	{
		const auto bytes = quint64(payload.size());
		QByteArray header(1, char(0x80 | opcode));
		if (bytes < 126) {
			header.append(char(0x80 | bytes));
		} else {
			const bool longLength = bytes > 65535;
			header.append(char(longLength ? 0xff : 0xfe));
			for (int shift = longLength ? 56 : 8; shift >= 0; shift -= 8)
				header.append(char((bytes >> shift) & 0xff));
		}
		const quint32 random = QRandomGenerator::global()->generate();
		const QByteArray mask(reinterpret_cast<const char *>(&random), sizeof(random));
		header.append(mask);
		for (qsizetype index = 0; index < payload.size(); ++index)
			payload[index] = char(payload.at(index) ^ mask.at(index % mask.size()));
		socket.write(header + payload);
	}

	void read()
	{
		buffer.append(socket.readAll());
		if (!upgraded && !finishHandshake())
			return;
		while (active && buffer.size() >= 2) {
			const auto flags = quint8(buffer.at(0));
			const auto sizeByte = quint8(buffer.at(1));
			const int opcode = flags & 0x0f;
			const bool last = flags & 0x80;
			quint64 length = sizeByte & 0x7f;
			qsizetype offset = 2;
			if (length >= 126) {
				const int count = length == 126 ? 2 : 8;
				if (buffer.size() < offset + count)
					return;
				length = 0;
				for (int index = 0; index < count; ++index)
					length = (length << 8) | quint8(buffer.at(offset++));
			}
			if ((flags & 0x70) || (sizeByte & 0x80) || length > maxMessageBytes ||
			    (opcode >= 8 && (!last || length > 125))) {
				fail();
				return;
			}
			if (buffer.size() - offset < qsizetype(length))
				return;
			const QByteArray payload = buffer.mid(offset, qsizetype(length));
			buffer.remove(0, offset + qsizetype(length));
			frame(opcode, last, payload);
		}
	}

	void frame(int opcode, bool last, const QByteArray &payload)
	{
		if (opcode == 9) {
			sendFrame(10, payload);
			return;
		}
		if (opcode == 10)
			return;
		if ((fragmenting ? opcode != 0 : opcode != 1) ||
		    fragments.size() + payload.size() > maxMessageBytes) {
			fail();
			return;
		}
		fragments.append(payload);
		fragmenting = !last;
		if (!last)
			return;
		const auto document = QJsonDocument::fromJson(fragments);
		fragments.clear();
		if (!document.isObject()) {
			fail();
			return;
		}
		message(document.object());
	}

	QTcpSocket socket;
	QByteArray path;
	QByteArray accept;
	QByteArray buffer;
	QByteArray fragments;
	std::function<void()> ready;
	std::function<void()> failed;
	std::function<void(const QJsonObject &)> message;
	quint16 port = 0;
	bool active = false;
	bool upgraded = false;
	bool fragmenting = false;
};

QString outputName(QString title, const QString &extension)
{
	static const QRegularExpression unsafe(QStringLiteral("[\\x00-\\x1f<>:\"/\\\\|?*]"));
	title = title.replace(unsafe, QStringLiteral(" ")).simplified().left(64);
	while (!title.isEmpty() && (title.endsWith(u'.') || title.endsWith(u' ') || title.back().isHighSurrogate()))
		title.chop(1);
	const auto stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"));
	const auto unique = QUuid::createUuid().toString(QUuid::Id128).left(8);
	const auto label = title.isEmpty() ? QStringLiteral("링크 녹화") : title;
	return QStringLiteral("%1_%2_%3.%4").arg(stamp, unique, label, extension);
}

QString playbackTime(double seconds)
{
	const auto total = int(qBound(0.0, seconds, double(maxRecordingMs / 1000)));
	const auto minutes = total / 60;
	return QStringLiteral("%1:%2").arg(minutes, 2, 10, u'0').arg(total % 60, 2, 10, u'0');
}
} // namespace

struct HeadlessLinkCapture::State {
	using Callback = std::function<void(const QJsonObject &)>;
	enum Phase { Idle, Launching, Opening, Capture, Closing };

	explicit State(HeadlessLinkCapture *controller)
		: owner(controller),
		  socket(controller, [this] { openTarget(); },
			 [this] {
				 if (running())
					 finish({}, owner->tr("브라우저 녹화 연결이 끊겼어요."));
			 },
			 [this](const QJsonObject &object) { response(object); })
	{
		ticker.setInterval(125);
		QObject::connect(&ticker, &QTimer::timeout, owner, [this] { tick(); });
		QObject::connect(&browser, &QProcess::readyReadStandardError, owner,
				 [this] { browser.readAllStandardError(); });
		QObject::connect(&browser, &QProcess::readyReadStandardOutput, owner,
				 [this] { browser.readAllStandardOutput(); });
		QObject::connect(&browser, &QProcess::errorOccurred, owner, [this] {
			if (running())
				finish({}, owner->tr("수브라우저 실행에 실패했어요."));
		});
		QObject::connect(&browser, &QProcess::finished, owner, [this] {
			if (running())
				finish({}, owner->tr("영상 녹화 중에 브라우저가 종료됐어요."));
			else if (phase == Closing)
				complete();
		});
#ifdef Q_OS_WIN
		browser.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
			args->flags |= CREATE_NO_WINDOW;
			args->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
			args->startupInfo->wShowWindow = SW_HIDE;
		});
		QObject::connect(&browser, &QProcess::started, owner, [this] { watchBrowserProcess(); });
#endif
	}

	~State()
	{
		phase = Idle;
		ticker.stop();
		socket.close();
		releaseBrowserJob();
		if (browser.state() != QProcess::NotRunning) {
			browser.kill();
			browser.waitForFinished(2500);
		}
	}

	bool running() const { return phase != Idle && phase != Closing; }

	void begin(const QString &path, const QUrl &address, const QString &directory)
	{
		if (phase != Idle)
			return;

		const QString scheme = address.scheme().toLower();
		if (!address.isValid() || address.host().isEmpty() || !address.userInfo().isEmpty() ||
		    (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))) {
			emit owner->finished({}, owner->tr("HTTP 또는 HTTPS 링크를 입력해 주세요."));
			return;
		}
		const QFileInfo binary(path);
		if (!binary.isAbsolute() || !binary.isFile()) {
			emit owner->finished({}, owner->tr("수브라우저 실행 파일을 찾지 못했어요."));
			return;
		}
		if (!QDir::isAbsolutePath(directory) || !QDir().mkpath(directory)) {
			emit owner->finished({}, owner->tr("녹화 저장 폴더를 열 수 없어요."));
			return;
		}
		profile = std::make_unique<QTemporaryDir>(QDir::temp().filePath(QStringLiteral("SuCloneLink-XXXXXX")));
		if (!profile->isValid()) {
			profile.reset();
			emit owner->finished({}, owner->tr("브라우저 임시 작업 폴더를 만들 수 없어요."));
			return;
		}

		url = address;
		outputDirectory = QDir(directory);
		sessionId.clear();
		frameId.clear();
		outputPath.clear();
		lastProgress.clear();
		contextId = 0;
		written = 0;
		playing = false;
		lastPosition = -1;
		pending = {};
		sequence = pendingId = 0;
		lifetime.start();
		phaseClock.start();
		phase = Launching;
		ticker.start();
		show(owner->tr("화면 없이 수브라우저를 여는 중"));
		browser.setProgram(binary.absoluteFilePath());
		browser.setArguments({QStringLiteral("--headless=new"),
				      QStringLiteral("--mute-audio"),
				      QStringLiteral("--remote-debugging-port=0"),
				      QStringLiteral("--remote-debugging-address=127.0.0.1"),
				      QStringLiteral("--user-data-dir=") + profile->path(),
				      QStringLiteral("--autoplay-policy=no-user-gesture-required"),
				      QStringLiteral("--no-first-run"),
				      QStringLiteral("--no-default-browser-check"),
				      QStringLiteral("--disable-extensions"),
				      QStringLiteral("--window-size=1280,720"),
				      QStringLiteral("about:blank")});
		browser.start();
	}

	void watchBrowserProcess()
	{
#ifdef Q_OS_WIN
		browserJob = CreateJobObjectW(nullptr, nullptr);
		if (!browserJob)
			return;
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		const auto process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE,
						 DWORD(browser.processId()));
		const bool attached = process &&
				      SetInformationJobObject(browserJob, JobObjectExtendedLimitInformation,
							      &limits, DWORD(sizeof(limits))) &&
				      AssignProcessToJobObject(browserJob, process);
		if (process)
			CloseHandle(process);
		if (!attached)
			releaseBrowserJob();
#endif
	}

	void releaseBrowserJob()
	{
#ifdef Q_OS_WIN
		if (browserJob) {
			CloseHandle(browserJob);
			browserJob = nullptr;
		}
#endif
	}

	void show(const QString &message)
	{
		if (lastProgress != message) {
			lastProgress = message;
			emit owner->progress(message);
		}
	}

	void call(const QString &method, const QJsonObject &params, bool target, Callback callback)
	{
		if (!socket.connected()) {
			finish({}, owner->tr("브라우저 연결을 열지 못했어요."));
			return;
		}
		pending = std::move(callback);
		pendingId = ++sequence;
		callClock.start();
		QJsonObject request{{QStringLiteral("id"), pendingId},
				    {QStringLiteral("method"), method},
				    {QStringLiteral("params"), params}};
		if (target)
			request.insert(QStringLiteral("sessionId"), sessionId);
		socket.send(request);
	}

	void response(const QJsonObject &message)
	{
		if (!running() || !pending || message.value(QStringLiteral("id")).toInt() != pendingId)
			return;
		auto callback = std::exchange(pending, {});
		callback(message);
	}

	void openTarget()
	{
		call(QStringLiteral("Target.createTarget"), {{QStringLiteral("url"), QStringLiteral("about:blank")}},
		     false, [this](const QJsonObject &created) {
			     const auto target = created.value(QStringLiteral("result"))
							 .toObject()
							 .value(QStringLiteral("targetId"))
							 .toString();
			     if (target.isEmpty()) {
				     finish({}, owner->tr("녹화할 브라우저 탭을 열 수 없어요."));
				     return;
			     }
			     call(QStringLiteral("Target.attachToTarget"),
				  {{QStringLiteral("targetId"), target}, {QStringLiteral("flatten"), true}}, false,
				  [this](const QJsonObject &attached) {
					  sessionId = attached.value(QStringLiteral("result"))
							      .toObject()
							      .value(QStringLiteral("sessionId"))
							      .toString();
					  if (sessionId.isEmpty()) {
						  finish({}, owner->tr("녹화할 브라우저 탭에 연결하지 못했어요."));
						  return;
					  }
					  navigate();
				  });
		     });
	}

	void navigate()
	{
		show(owner->tr("링크에서 재생할 영상 찾는 중"));
		call(QStringLiteral("Page.navigate"),
		     {{QStringLiteral("url"), url.toString(QUrl::FullyEncoded)}}, true,
		     [this](const QJsonObject &message) {
			     const auto result = message.value(QStringLiteral("result")).toObject();
			     frameId = result.value(QStringLiteral("frameId")).toString();
			     if (frameId.isEmpty() || !result.value(QStringLiteral("errorText")).toString().isEmpty() ||
				 result.value(QStringLiteral("isDownload")).toBool()) {
				     finish({}, owner->tr("이 링크는 브라우저에서 영상으로 열리지 않아요."));
				     return;
			     }
			     phase = Capture;
			     phaseClock.restart();
		     });
	}

	void createWorld()
	{
		call(QStringLiteral("Page.createIsolatedWorld"),
		     {{QStringLiteral("frameId"), frameId}, {QStringLiteral("worldName"), QString::fromLatin1(worldName)}},
		     true, [this](const QJsonObject &message) {
			     contextId = message.value(QStringLiteral("result"))
						 .toObject()
						 .value(QStringLiteral("executionContextId"))
						 .toInt();
			     if (!contextId)
				     return;
			     evaluate(QString::fromUtf8(headlessLinkCaptureScript), [this](const QJsonValue &value) {
				     if (!value.toBool())
					     contextId = 0;
			     });
		     });
	}

	void evaluate(const QString &expression, std::function<void(const QJsonValue &)> callback)
	{
		call(QStringLiteral("Runtime.evaluate"),
		     {{QStringLiteral("expression"), expression},
		      {QStringLiteral("contextId"), contextId},
		      {QStringLiteral("returnByValue"), true},
		      {QStringLiteral("awaitPromise"), true}},
		     true, [this, callback = std::move(callback)](const QJsonObject &message) {
			     const auto result = message.value(QStringLiteral("result")).toObject();
			     if (message.contains(QStringLiteral("error")) ||
				 result.contains(QStringLiteral("exceptionDetails"))) {
				     if (playing || written > 0)
					     finish({}, owner->tr("영상 페이지가 바뀌어 녹화를 계속할 수 없어요."));
				     else
					     contextId = 0;
				     return;
			     }
			     callback(result.value(QStringLiteral("result")).toObject().value(QStringLiteral("value")));
		     });
	}

	bool append(const QJsonObject &item, const QByteArray &data)
	{
		const QByteArray bytes = QByteArray::fromBase64(data, QByteArray::AbortOnBase64DecodingErrors);
		if (bytes.isEmpty()) {
			finish({}, owner->tr("브라우저에서 녹화 데이터를 읽지 못했어요."));
			return false;
		}
		if (written + bytes.size() > maxRecordingBytes) {
			finish({}, owner->tr("링크 녹화의 최대 파일 크기 16 GB를 넘겼어요."));
			return false;
		}
		if (!output) {
			const auto mime = item.value(QStringLiteral("mime")).toString();
			QString extension;
			if (mime.startsWith(QStringLiteral("video/mp4")) && bytes.left(32).contains("ftyp"))
				extension = QStringLiteral("mp4");
			else if (mime.startsWith(QStringLiteral("video/webm")) &&
				 bytes.startsWith(QByteArray::fromHex("1a45dfa3")))
				extension = QStringLiteral("webm");
			if (extension.isEmpty()) {
				finish({}, owner->tr("저장할 영상의 형식을 확인하지 못했어요."));
				return false;
			}
			outputPath = outputDirectory.filePath(outputName(item.value(QStringLiteral("title")).toString(), extension));
			output = std::make_unique<QSaveFile>(outputPath);
			output->setDirectWriteFallback(false);
			if (!output->open(QIODevice::WriteOnly)) {
				finish({}, owner->tr("녹화 파일을 만들 수 없어요."));
				return false;
			}
		}
		if (output->write(bytes) != bytes.size()) {
			finish({}, owner->tr("녹화 파일을 저장할 수 없어요. 저장 공간을 확인해 주세요."));
			return false;
		}
		written += bytes.size();
		return true;
	}

	void readCapture(const QJsonValue &value)
	{
		const auto item = value.toObject();
		const auto state = item.value(QStringLiteral("state")).toString();
		if (state == QStringLiteral("error")) {
			finish({}, item.value(QStringLiteral("error")).toString());
			return;
		}
		const auto data = item.value(QStringLiteral("chunk")).toString().toLatin1();
		if (!data.isEmpty() && !append(item, data))
			return;

		if (state == QStringLiteral("recording")) {
			const double time = item.value(QStringLiteral("time")).toDouble();
			if (!playing || qAbs(time - lastPosition) >= 0.025) {
				lastPosition = time;
				lastFrame.start();
			}
			playing = true;
			const double duration = item.value(QStringLiteral("duration")).toDouble();
			if (duration > 0)
				show(owner->tr("링크 녹화 중 · %1 / %2").arg(playbackTime(time), playbackTime(duration)));
			else
				show(owner->tr("링크 녹화 중 · %1").arg(playbackTime(time)));
		} else if (state == QStringLiteral("finishing") || state == QStringLiteral("done")) {
			show(owner->tr("녹화 파일 마무리 중"));
		} else {
			const auto detail = item.value(QStringLiteral("detail")).toString();
			show(detail.isEmpty() ? owner->tr("링크에서 재생할 영상 찾는 중") : detail);
		}

		if (state != QStringLiteral("done") || item.value(QStringLiteral("remaining")).toInt() > 0)
			return;
		if (!output || written <= 0 || !output->commit()) {
			finish({}, owner->tr("완성된 녹화 파일을 저장하지 못했어요."));
			return;
		}
		output.reset();
		finish(outputPath, {});
	}

	void tick()
	{
		if (phase == Closing) {
			if (phaseClock.elapsed() > 2400 && browser.state() != QProcess::NotRunning) {
				releaseBrowserJob();
				browser.kill();
			}
			return;
		}
		if (!running())
			return;
		if (lifetime.elapsed() > maxRecordingMs) {
			finish({}, owner->tr("링크 녹화의 최대 실행 시간 8시간을 넘겼어요."));
			return;
		}
		if (pending && callClock.elapsed() > 12000) {
			finish({}, owner->tr("브라우저가 녹화 요청에 응답하지 않아요."));
			return;
		}
		if (phase == Launching) {
			QFile portFile(QDir(profile->path()).filePath(QStringLiteral("DevToolsActivePort")));
			if (portFile.open(QIODevice::ReadOnly)) {
				bool validPort = false;
				const auto port = portFile.readLine(64).trimmed().toUShort(&validPort);
				const auto path = portFile.readLine(256).trimmed();
				static const QRegularExpression expected(
					QStringLiteral("^/devtools/browser/[0-9a-fA-F-]{36}$"));
				if (validPort && port > 0 && expected.match(QString::fromLatin1(path)).hasMatch()) {
					phase = Opening;
					phaseClock.restart();
					socket.open(port, path);
					return;
				}
			}
			if (phaseClock.elapsed() > 15000)
				finish({}, owner->tr("수브라우저의 로컬 녹화 연결이 열리지 않았어요."));
			return;
		}
		if (phase == Opening) {
			if (phaseClock.elapsed() > 22000)
				finish({}, owner->tr("수브라우저에 연결하는 데 너무 오래 걸려요."));
			return;
		}
		if (!playing && phaseClock.elapsed() > 60000) {
			finish({}, owner->tr("재생할 영상을 찾지 못했어요. 링크, 로그인 또는 보호 여부를 확인해 주세요."));
			return;
		}
		if (playing && lastFrame.elapsed() > 45000) {
			finish({}, owner->tr("영상 재생이 오래 멈춰 녹화를 마치지 못했어요."));
			return;
		}
		if (pending)
			return;
		if (!contextId)
			createWorld();
		else
			evaluate(QStringLiteral("globalThis.suCloneLinkPoll?.()"), [this](const QJsonValue &value) {
				if (value.isObject())
					readCapture(value);
				else if (!playing)
					contextId = 0;
				else
					finish({}, owner->tr("영상 페이지가 바뀌어 녹화를 계속할 수 없어요."));
			});
	}

	void finish(const QString &path, const QString &error)
	{
		if (!running())
			return;
		finalPath = path;
		finalError = error;
		phase = Closing;
		phaseClock.restart();
		pending = {};
		output.reset();
		if (browser.state() == QProcess::NotRunning) {
			complete();
			return;
		}
		if (socket.connected()) {
			socket.send({{QStringLiteral("id"), ++sequence},
				     {QStringLiteral("method"), QStringLiteral("Browser.close")}});
		} else {
			releaseBrowserJob();
			browser.kill();
		}
	}

	void complete()
	{
		phase = Idle;
		ticker.stop();
		socket.close();
		releaseBrowserJob();
		profile.reset();
		const auto path = std::exchange(finalPath, {});
		const auto error = std::exchange(finalError, {});
		emit owner->finished(path, error);
	}

	HeadlessLinkCapture *owner;
	QProcess browser;
	QTimer ticker;
	DevToolsSocket socket;
	std::unique_ptr<QTemporaryDir> profile;
	std::unique_ptr<QSaveFile> output;
	QUrl url;
	QDir outputDirectory;
	QString outputPath;
	QString lastProgress;
	QString finalPath;
	QString finalError;
	QString sessionId;
	QString frameId;
	QElapsedTimer phaseClock;
	QElapsedTimer callClock;
	QElapsedTimer lifetime;
	QElapsedTimer lastFrame;
	Callback pending;
	double lastPosition = -1;
	qint64 written = 0;
	int sequence = 0;
	int pendingId = 0;
	int contextId = 0;
	Phase phase = Idle;
	bool playing = false;
#ifdef Q_OS_WIN
	HANDLE browserJob = nullptr;
#endif
};

HeadlessLinkCapture::HeadlessLinkCapture(QObject *parent) : QObject(parent), state(std::make_unique<State>(this)) {}

HeadlessLinkCapture::~HeadlessLinkCapture() = default;

void HeadlessLinkCapture::start(const QString &browser, const QUrl &url, const QString &outputDir)
{
	state->begin(browser, url, outputDir);
}

void HeadlessLinkCapture::cancel()
{
	state->finish({}, tr("링크 녹화를 취소했어요."));
}
