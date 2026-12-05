#pragma once

inline constexpr wchar_t PreviewPlayerScript[] = LR"JS(
let subtitleTrack;
let mediaId = '';
let heldSeekKey = '';
let nextSeekRepeat = 0;
player.addEventListener('error', () => {
    if (mediaId && player.error?.code === MediaError.MEDIA_ERR_SRC_NOT_SUPPORTED) {
        window.chrome.webview.postMessage('media-unsupported:' + mediaId);
    }
});

player.addEventListener('loadeddata', () => {
    // Audio can become playable even when the browser did not open the video track.
    if (mediaId && player.videoWidth === 0 && player.videoHeight === 0) {
        window.chrome.webview.postMessage('media-without-picture:' + mediaId);
    }
});

function setSubtitles(source) {
    if (subtitleTrack) {
        subtitleTrack.mode = 'hidden';
        while (subtitleTrack.cues.length) subtitleTrack.removeCue(subtitleTrack.cues[0]);
    }
    if (!source.trim()) {
        if (subtitleTrack) subtitleTrack.mode = 'disabled';
        return;
    }

    const timing = /^(\d{1,3}):(\d{2}):(\d{2})[,.](\d{3})\s+-->\s+(\d{1,3}):(\d{2}):(\d{2})[,.](\d{3})(?:\s|$)/;
    const seconds = (hours, minutes, seconds, millis) =>
        Number(hours) * 3600 + Number(minutes) * 60 + Number(seconds) + Number(millis) / 1000;
    for (const block of source.replace(/\r\n?/g, '\n').trim().split(/\n[ \t]*\n+/)) {
        const lines = block.split('\n');
        const timeIndex = /^\d+$/.test(lines[0].trim()) ? 1 : 0;
        const time = lines[timeIndex]?.trim().match(timing);
        if (!time || timeIndex + 1 === lines.length) continue;
        const start = seconds(...time.slice(1, 5));
        const end = seconds(...time.slice(5, 9));
        if (end <= start) continue;

        if (!subtitleTrack) {
            subtitleTrack = player.addTextTrack('subtitles', 'SRT');
            subtitleTrack.mode = 'hidden';
        }
        subtitleTrack.addCue(new VTTCue(start, end, lines.slice(timeIndex + 1).join('\n')));
    }
    if (subtitleTrack) subtitleTrack.mode = subtitleTrack.cues.length ? 'showing' : 'disabled';
}

function seekBy(seconds) {
    if (!player.seekable.length || !Number.isFinite(player.duration)) return;
    const position = player.currentTime;
    const target = Math.max(0, Math.min(player.duration, position + seconds));
    if (target !== position) player.currentTime = target;
}

function togglePlayback() {
    if (player.paused) player.play().catch(() => {});
    else player.pause();
}

function toggleFullscreen() {
    window.chrome.webview.postMessage('toggle-fullscreen');
}

fullscreenButton.addEventListener('click', event => {
    if (event.isTrusted) toggleFullscreen();
});

videoSurface.addEventListener('click', event => {
    if (!event.isTrusted) return;
    togglePlayback();
    window.chrome.webview.postMessage('focus-player');
});

player.addEventListener('pointerdown', event => {
    if (!event.isTrusted) return;
    if (!nativeInput) player.focus({ preventScroll: true });
    window.chrome.webview.postMessage('focus-player');
});
player.addEventListener('click', event => {
    if (event.isTrusted) window.chrome.webview.postMessage('focus-player');
});

document.addEventListener('keydown', event => {
    const focus = document.activeElement;
    const playerDocumentHasFocus = focus === document.body || focus === document.documentElement;
    if ((!playerDocumentHasFocus && focus !== player && focus !== videoSurface && focus !== fullscreenButton) ||
        event.altKey || event.ctrlKey || event.shiftKey || event.metaKey) {
        heldSeekKey = '';
        return;
    }
    if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
        event.preventDefault();
        event.stopImmediatePropagation();
        const now = performance.now();
        const direction = event.key === 'ArrowLeft' ? -1 : 1;
        if (!event.repeat) {
            heldSeekKey = event.key;
            nextSeekRepeat = now + seekHoldDelay;
            seekBy(direction * seekStepSeconds);
        } else if (heldSeekKey === event.key && now >= nextSeekRepeat) {
            nextSeekRepeat = now + seekRepeatInterval;
            seekBy(direction * seekRepeatSeconds);
        }
        return;
    }
    const actions = {
        ' ': togglePlayback,
        Enter: toggleFullscreen,
    };
    const action = Object.hasOwn(actions, event.key) ? actions[event.key] : null;
    if (!action) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    if (!event.repeat) action();
}, true);
document.addEventListener('keyup', event => {
    if (event.key === heldSeekKey) heldSeekKey = '';
}, true);
window.addEventListener('blur', () => { heldSeekKey = ''; });

window.chrome.webview.addEventListener('message', event => {
    const media = event.data;
    if (media === 'fullscreen:on' || media === 'fullscreen:off') {
        const fullscreen = media === 'fullscreen:on';
        fullscreenButton.textContent = fullscreen ? '退出全屏' : '全屏';
        fullscreenButton.title = fullscreen ? '退出全屏 (Enter / Esc)' : '全屏 (Enter)';
        fullscreenButton.setAttribute('aria-pressed', String(fullscreen));
        return;
    }
    heldSeekKey = '';
    const boundary = media.indexOf('\n');
    const subtitleStart = boundary < 0 ? -1 : media.indexOf('\n', boundary + 1);
    mediaId = subtitleStart < 0 ? '' : media.slice(boundary + 1, subtitleStart);
    player.pause();
    if (!mediaId) player.removeAttribute('src');
    else player.src = media.slice(0, boundary);
    player.load();
    setSubtitles(mediaId ? media.slice(subtitleStart + 1) : '');
    if (mediaId && autoplay) player.play().catch(() => {});
});
window.chrome.webview.postMessage('player-ready');
)JS";
