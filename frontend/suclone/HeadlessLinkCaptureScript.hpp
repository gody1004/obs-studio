#pragma once

inline constexpr char headlessLinkCaptureScript[] = R"SuCloneScript(
(() => {
  if (globalThis.suCloneLinkPoll) return true;

  const formats = [
    'video/mp4;codecs=avc1.420034,mp4a.40.2',
    'video/mp4;codecs=avc1,mp4a.40.2',
    'video/webm;codecs=vp9,opus',
    'video/webm;codecs=vp8,opus',
  ];
  const chunks = [];
  const checked = new WeakSet();
  const queueLimit = 48 * 1024 * 1024;
  const transportChunkSize = 768 * 1024;
  let queueBytes = 0;
  let video, recorder, stream;
  let phase = 'searching';
  let error = '';
  let mime = '';
  let detail = '';
  let guardedAt = 0;

  function fail(message) {
    if (phase === 'error' || phase === 'done') return;
    phase = 'error';
    error = message;
    if (recorder && recorder.state !== 'inactive') recorder.stop();
    if (stream) stream.getTracks().forEach(track => track.stop());
    if (video) video.pause();
  }

  function watchEncryption(element) {
    if (checked.has(element)) return;
    checked.add(element);
    element.addEventListener('encrypted', () => {
      if (element === video || (!video && element.getBoundingClientRect().width > 16))
        fail('보호된 영상은 링크 녹화를 지원하지 않아요.');
    });
  }

  function selectVideo() {
    const candidates = [...document.querySelectorAll('video')];
    candidates.forEach(watchEncryption);
    const visible = candidates.map(element => {
      const box = element.getBoundingClientRect();
      return {element, area: box.width * box.height};
    }).filter(candidate => candidate.area > 256)
      .sort((a, b) => b.area - a.area);
    return visible.find(({element}) => element.videoWidth > 0 && !element.error)?.element;
  }

  function waitForSeek(element) {
    return new Promise(resolve => {
      const done = () => { clearTimeout(timeout); resolve(); };
      const timeout = setTimeout(() => {
        element.removeEventListener('seeked', done);
        resolve();
      }, 2000);
      element.addEventListener('seeked', done, {once: true});
    });
  }

  async function startRecording(element) {
    phase = 'preparing';
    video = element;
    if (video.mediaKeys) {
      fail('보호된 영상은 링크 녹화를 지원하지 않아요.');
      return;
    }
    if (typeof video.captureStream !== 'function' || typeof MediaRecorder === 'undefined') {
      fail('이 브라우저에서 영상 녹화를 시작할 수 없어요.');
      return;
    }
    video.pause();
    if (Number.isFinite(video.duration) && video.seekable.length) {
      const firstTime = video.seekable.start(0);
      if (video.currentTime > firstTime + 0.05) {
        const seek = waitForSeek(video);
        video.currentTime = firstTime;
        await seek;
      }
    }
    if (phase === 'error') return;
    video.muted = false;
    video.volume = 1;
    stream = video.captureStream();
    if (!stream.getVideoTracks().length) {
      fail('이 페이지의 영상 트랙에 접근할 수 없어요.');
      return;
    }

    for (const type of formats) {
      if (!MediaRecorder.isTypeSupported(type)) continue;
      try {
        recorder = new MediaRecorder(stream, {
          mimeType: type,
          videoBitsPerSecond: Math.min(15000000, Math.max(2800000, video.videoWidth * video.videoHeight * 3)),
          audioBitsPerSecond: 160000,
        });
        break;
      } catch {}
    }
    if (!recorder) {
      fail('이 브라우저에서 사용할 녹화 코덱을 찾지 못했어요.');
      return;
    }
    mime = recorder.mimeType;
    recorder.addEventListener('dataavailable', event => {
      if (!event.data.size || phase === 'error') return;
      queueBytes += event.data.size;
      if (queueBytes > queueLimit) {
        fail('저장 처리 속도가 영상을 따라가지 못했어요.');
        return;
      }
      chunks.push(event.data);
    });
    recorder.addEventListener('error', () => fail('영상의 인코딩이 중단됐어요.'));
    recorder.addEventListener('stop', () => {
      stream.getTracks().forEach(track => track.stop());
      if (phase !== 'error') phase = 'done';
    });
    video.addEventListener('ended', () => {
      if (recorder.state !== 'inactive') {
        phase = 'finishing';
        recorder.stop();
      }
    }, {once: true});
    video.addEventListener('error', () => fail('영상 재생이 중단됐어요.'), {once: true});

    try {
      recorder.start(500);
      phase = 'recording';
      await video.play();
    } catch {
      fail('페이지에서 영상 재생 또는 녹화를 시작하지 못했어요.');
    }
  }

  function checkPage() {
    if (phase !== 'searching') return;
    if (/^(?:accounts\.google\.com|consent\.youtube\.com)$/.test(location.hostname)) {
      fail('먼저 로그인이나 동의가 필요한 링크예요.');
      return;
    }
    if (document.querySelector('#movie_player.ad-showing, #movie_player.ad-interrupting')) {
      detail = '광고 재생이 끝나기를 기다리는 중';
      return;
    }
    detail = '';
    const candidate = selectVideo();
    if (candidate) {
      if (candidate.readyState < 2) return;
      startRecording(candidate).catch(error => {
        if (error?.name === 'SecurityError' || error?.name === 'NotSupportedError')
          fail('이 사이트의 영상은 링크 녹화에 사용할 수 없어요.');
        else fail('영상 녹화를 시작하지 못했어요.');
      });
      return;
    }
    const playerError = document.querySelector('yt-playability-error-supported-renderers, #player-error-message-container');
    const mediaError = [...document.querySelectorAll('video')].some(element => element.error);
    if ((playerError?.textContent.trim() && playerError.getBoundingClientRect().height > 0) || mediaError) {
      if (!guardedAt) guardedAt = performance.now();
      if (performance.now() - guardedAt > 3500)
        fail('이 링크에서 영상을 재생할 수 없어요. 로그인 및 재생 제한을 확인해 주세요.');
    }
  }

  function base64(blob) {
    return new Promise((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => resolve(reader.result.slice(reader.result.lastIndexOf(',') + 1));
      reader.onerror = reject;
      reader.readAsDataURL(blob);
    });
  }

  globalThis.suCloneLinkPoll = async () => {
    checkPage();
    let chunk = '';
    if (chunks.length && phase !== 'error') {
      const blob = chunks[0].slice(0, transportChunkSize);
      if (blob.size === chunks[0].size) chunks.shift();
      else chunks[0] = chunks[0].slice(blob.size);
      queueBytes -= blob.size;
      chunk = await base64(blob);
    }
    return {
      state: phase, error, chunk, mime, detail,
      remaining: chunks.length,
      time: Number.isFinite(video?.currentTime) ? video.currentTime : 0,
      duration: Number.isFinite(video?.duration) ? video.duration : 0,
      title: document.title,
    };
  };
  return true;
})()
)SuCloneScript";
