#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

namespace RecordingName {
inline QString cleanTitle(QString title)
{
	static const QRegularExpression browser(QStringLiteral(R"(\s+[-–—]\s+(?:Su브라우저|수브라우저|SuBrowser)$)"),
					       QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression site(QStringLiteral(R"(\s+[-–—|]\s+(?:YouTube(?: Music)?|Vimeo|Twitch|Patreon|Netflix|TikTok|Bilibili|CHZZK|SOOP)$)"),
					    QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression count(QStringLiteral(R"(^\(\d+\)\s+)"));
	static const QRegularExpression unsafe(QStringLiteral(R"([\x00-\x1f<>:"/\\|?*\x{202a}-\x{202e}\x{2066}-\x{2069}])"));
	title = title.trimmed().remove(browser).remove(site).remove(count).trimmed();
	if (title.startsWith(QStringLiteral("SuCloneWindow-")) || title == QStringLiteral("Su브라우저") ||
	    title == QStringLiteral("새 탭") || title == QStringLiteral("YouTube") ||
	    title.startsWith(QStringLiteral("https://")) || title.startsWith(QStringLiteral("http://")))
		return {};
	return title.replace(unsafe, QStringLiteral(" ")).simplified();
}

// Use the existing unique output until the encoder closes it. Never replace an
// earlier recording, even if another job finishes with the same title.
inline QString finalize(const QString &path, const QString &title)
{
	const QFileInfo file(path);
	const QDir dir = file.absoluteDir();
	const QString extension = u'.' + file.suffix();
	const qsizetype limit = qMin<qsizetype>(200, 259 - dir.absolutePath().size() - 1 - extension.size() - 12);
	if (limit < 1 || title.isEmpty())
		return path;
	QString stem = title.left(limit);
	while (!stem.isEmpty() && (stem.endsWith(u'.') || stem.endsWith(u' ') || stem.back().isHighSurrogate()))
		stem.chop(1);
	if (stem.isEmpty())
		return path;
	static const QRegularExpression device(
		QStringLiteral(R"(^(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:COM|LPT)[0-9¹²³]) *(?:\.|$))"),
		QRegularExpression::CaseInsensitiveOption);
	if (device.match(stem).hasMatch())
		stem.prepend(u'_');
	for (int i = 0; i < 10000; ++i) {
		const QString suffix = i ? QStringLiteral(" (%1)").arg(i) : QString();
		const QString target = dir.filePath(stem + suffix + extension);
		if (QFileInfo::exists(target))
			continue;
		if (QFile::rename(path, target))
			return target;
		if (!QFileInfo::exists(target))
			break;
	}
	return path;
}
} // namespace RecordingName
