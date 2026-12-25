#pragma once

#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <cmath>
#include <windows.h>
#include <mmsystem.h>

namespace SaveChime {
inline QByteArray wave()
{
	constexpr int rate = 24000;
	constexpr int samples = rate * 38 / 100;
	QByteArray bytes;
	QDataStream out(&bytes, QIODevice::WriteOnly);
	out.setByteOrder(QDataStream::LittleEndian);
	out.writeRawData("RIFF", 4);
	out << quint32(36 + 2 * samples);
	out.writeRawData("WAVEfmt ", 8);
	out << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(2 * rate) << quint16(2) << quint16(16);
	out.writeRawData("data", 4);
	out << quint32(2 * samples);
	for (int i = 0; i < samples; ++i) {
		const double t = double(i) / rate;
		const double phase = 6.283185307179586 * 620.0 * t;
		const double envelope = (1.0 - std::exp(-t * 140)) * std::exp(-t * 15) * (1.0 - double(i) / samples);
		out << qint16(1950 * envelope * (std::sin(phase) + 0.11 * std::sin(2.01 * phase)));
	}
	return bytes;
}

inline void play()
{
	// The asynchronous WinMM player retains this buffer until playback ends.
	static const QByteArray sound = wave();
	PlaySoundA(sound.constData(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT | SND_NOSTOP);
}
} // namespace SaveChime
