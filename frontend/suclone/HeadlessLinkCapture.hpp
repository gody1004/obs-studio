#pragma once

#include <QObject>
#include <QString>
#include <QUrl>

#include <memory>

class HeadlessLinkCapture final : public QObject {
	Q_OBJECT

public:
	explicit HeadlessLinkCapture(QObject *parent = nullptr);
	~HeadlessLinkCapture() override;

	void start(const QString &browser, const QUrl &url, const QString &outputDir);
	void cancel();

signals:
	void progress(const QString &message);
	void finished(const QString &path, const QString &error);

private:
	struct State;
	std::unique_ptr<State> state;
};
