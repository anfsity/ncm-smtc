// Idempotent observer injected into NetEase 3.x main renderer page (app.html).
//
// Cross-version hardening strategy:
// 1. Subscribes to native `audioplayer.*` events only after `LegacyHacker` is bound (when
//    available), picking an unused slot in `REGISTER_CALL_NS_LISTENER_MAP` (`pc-new` -> `nej`)
//    or chaining onto an existing listener so NetEase's `websdk` handlers stay untouched.
// 2. Transforms raw positional native args into named JSON objects before pushing over CDP so
//    minor NetEase updates appending trailing arguments never break C++ decoding.
// 3. Discovers the Redux store via React Fiber BFS with bounded cold-start retries.
// 4. Provides `player.onaction` dispatch with native + DOM fallbacks for Play/Pause/Next/Prev.
(() => {
  const push = (src, name, payload) => {
    try {
      if (typeof window.__ncmSmtcPush === 'function') {
        window.__ncmSmtcPush(JSON.stringify({ src, name, payload }));
      }
    } catch (_) {}
  };

  if (window.__ncmSmtcBridge && typeof window.__ncmSmtcBridge.cleanup === 'function') {
    try {
      window.__ncmSmtcBridge.cleanup();
    } catch (_) {}
  }

  // Normalizes raw positional native callback args into stable named objects.
  // e.g. audioplayer.onSeek(["pid", "", 0, 60, ...extra]) -> { play_id: "pid", target_sec: 60 }
  const formatNativePayload = {
    'audioplayer.onLoad': (args) => ({
      play_id: String(args[0] || ''),
      duration_sec: Number(args[1] && args[1].duration) || 0,
    }),
    'audioplayer.onPlayProgress': (args) => ({
      play_id: String(args[0] || ''),
      position_sec: Number(args[1]) || 0,
      buffered_ratio: Number(args[2]) || 0,
    }),
    'audioplayer.onPlayState': (args) => ({
      play_id: String(args[0] || ''),
      tag: String(args[1] || ''),
      state: Number(args[2] ?? 0),
    }),
    'audioplayer.onSeek': (args) => ({
      play_id: String(args[0] || ''),
      target_sec: Number(args[3] ?? args[1] ?? 0) || 0,
    }),
    'audioplayer.onBuffering': (args) => ({
      play_id: String(args[0] || ''),
      is_buffering: Boolean(Number(args[1] || 0)),
    }),
  };

  // Fallback player-bar DOM click when LegacyHacker is unavailable in a given NetEase build.
  const clickControlFallback = (action) => {
    const selectors = {
      prev: '.cmd-icon-prev, [aria-label="prev"], button[title*="上一首"], [title*="上一首"]',
      next: '.cmd-icon-next, [aria-label="next"], button[title*="下一首"], [title*="下一首"]',
      play: '[aria-label="play"], .cmd-icon-play, #btn_pc_minibar_play, button[title*="播放"]',
      pause: '[aria-label="pause"], .cmd-icon-pause, #btn_pc_minibar_play, button[title*="暂停"]',
    };
    const sel = selectors[action];
    if (!sel) return false;
    const el = document.querySelector(sel);
    if (!el) return false;
    const target = el.closest('button') || el;
    target.click();
    return true;
  };

  const state = {
    lastPlayId: '',
    lastSnapJson: '',
    legacyHacker: null,
    store: null,
    unsub: null,
    retryTimer: null,
    nativeRegistrations: [],

    detachNativeListeners() {
      const map = this.legacyHacker && this.legacyHacker.REGISTER_CALL_NS_LISTENER_MAP;
      for (const reg of this.nativeRegistrations) {
        try {
          if (map && map[reg.slot] && map[reg.slot][reg.ev] === reg.listener) {
            if (reg.previous) {
              map[reg.slot][reg.ev] = reg.previous;
            } else {
              delete map[reg.slot][reg.ev];
            }
          } else if (window.channel && typeof window.channel.registerCall === 'function') {
            const replacement = reg.previous || (() => {});
            replacement._from = reg.slot;
            window.channel.registerCall(reg.ev, replacement);
          }
        } catch (_) {}
      }
      this.nativeRegistrations = [];
    },

    // Attaches native audioplayer.* observers onto an unoccupied LegacyHacker slot (or wraps an
    // occupied non-websdk slot without clobbering it).
    attachNativeListeners() {
      this.detachNativeListeners();
      if (!window.channel || typeof window.channel.registerCall !== 'function') {
        return false;
      }

      const map = this.legacyHacker && this.legacyHacker.REGISTER_CALL_NS_LISTENER_MAP;
      for (const [ev, format] of Object.entries(formatNativePayload)) {
        let slot = 'pc-new';
        let previous = null;

        if (map) {
          if (!map['pc-new'] || !map['pc-new'][ev]) {
            slot = 'pc-new';
          } else if (!map.nej || !map.nej[ev]) {
            slot = 'nej';
          } else {
            slot = 'pc-new';
            previous = map['pc-new'][ev];
          }
        }

        const listener = (...args) => {
          if (typeof previous === 'function') {
            try {
              previous(...args);
            } catch (_) {}
          }
          if (args.length > 0 && typeof args[0] === 'string' && args[0]) {
            state.lastPlayId = args[0];
          }
          push('native', ev, format(args));
        };
        listener._from = slot;
        window.channel.registerCall(ev, listener);
        this.nativeRegistrations.push({ ev, slot, listener, previous });
      }
      return true;
    },

    cleanup() {
      if (this.retryTimer != null) {
        clearInterval(this.retryTimer);
        this.retryTimer = null;
      }
      if (typeof this.unsub === 'function') {
        try {
          this.unsub();
        } catch (_) {}
        this.unsub = null;
      }
      this.detachNativeListeners();
    },

    // Dispatches an inbound SMTC control command into NetEase.
    // NOTE: `LegacyHacker.REGISTER_CALL_STUB['player.onaction']` is the fan-out stub function
    // itself (matching NetEase's built-in SMTC path).
    dispatch(action, arg) {
      const invokeAction = (name) => {
        const stub = this.legacyHacker && this.legacyHacker.REGISTER_CALL_STUB;
        const entry = stub && stub['player.onaction'];
        if (typeof entry === 'function') {
          entry(name, 'smtc');
          return true;
        }
        const fn = entry && (entry.websdk || entry.nej);
        if (typeof fn === 'function') {
          fn(name, 'smtc');
          return true;
        }
        return false;
      };

      if (action === 'seek') {
        if (window.legacyNativeCmder && this.lastPlayId) {
          window.legacyNativeCmder.call('audioplayer.seek', this.lastPlayId, '', Number(arg));
          return 'seek-ok';
        }
        return 'seek-no-play-id';
      }

      if (action === 'play' || action === 'pause' || action === 'next' || action === 'prev') {
        if (invokeAction(action)) {
          return 'action-ok';
        }
        if (window.legacyNativeCmder && this.lastPlayId) {
          if (action === 'play') {
            window.legacyNativeCmder.call('audioplayer.resume', this.lastPlayId);
            return 'fallback-resume';
          }
          if (action === 'pause') {
            window.legacyNativeCmder.call('audioplayer.pause', this.lastPlayId);
            return 'fallback-pause';
          }
        }
        if (clickControlFallback(action)) {
          return 'fallback-dom';
        }
        return 'action-unavailable';
      }

      if (action === 'shuffle' || action === 'repeat' || action === 'rate') {
        const store = this.store || findReduxStore();
        if (!store || typeof store.dispatch !== 'function') {
          return 'redux-unavailable';
        }
        this.store = store;
        const playing = (store.getState && store.getState().playing) || {};

        if (action === 'shuffle') {
          let target = 'playRandom';
          if (!arg) {
            const prev = playing.lastPlayingMode;
            target =
              prev === 'playCycle' || prev === 'playOneCycle' || prev === 'playOrder'
                ? prev
                : 'playCycle';
          }
          store.dispatch({
            type: 'playing/switchPlayingMode',
            payload: { playingMode: target, HeartBeatFlage: false },
          });
          return 'shuffle-ok:' + target;
        }

        if (action === 'repeat') {
          const modeMap = {
            none: 'playOrder',
            track: 'playOneCycle',
            list: 'playCycle',
          };
          const target = modeMap[String(arg)] || 'playCycle';
          store.dispatch({
            type: 'playing/switchPlayingMode',
            payload: { playingMode: target, HeartBeatFlage: false },
          });
          return 'repeat-ok:' + target;
        }

        if (action === 'rate') {
          const parsed = Number(arg);
          if (!Number.isFinite(parsed) || parsed <= 0) {
            return 'rate-invalid';
          }
          const clamped = Math.min(2.0, Math.max(0.5, parsed));
          const isVoice = playing.resourceType === 'voice';
          store.dispatch({
            type: 'playing/switchPlayingSpeed',
            payload: { playingSpeed: clamped, isTrack: !isVoice },
          });
          return 'rate-ok:' + clamped;
        }
      }

      return 'unsupported';
    },
  };

  window.__ncmSmtcBridge = state;

  // Walks React Fiber nodes from `#root` to locate the Redux store holding the `playing` slice.
  const findReduxStore = () => {
    const root = document.getElementById('root');
    if (!root) return null;
    const key = Object.keys(root).find((k) => k.startsWith('__reactContainer'));
    if (!key) return null;
    const queue = [root[key]];
    const seen = new Set();
    let steps = 0;
    while (queue.length > 0 && steps < 4000) {
      steps++;
      const node = queue.shift();
      if (!node || typeof node !== 'object' || seen.has(node)) continue;
      seen.add(node);
      const candidates = [
        node.memoizedProps && node.memoizedProps.store,
        node.pendingProps && node.pendingProps.store,
        node.stateNode && node.stateNode.store,
      ];
      for (const cand of candidates) {
        if (cand && typeof cand.getState === 'function' && typeof cand.subscribe === 'function') {
          try {
            const st = cand.getState();
            if (st && st.playing) return cand;
          } catch (_) {}
        }
      }
      if (node.child) queue.push(node.child);
      if (node.sibling) queue.push(node.sibling);
    }
    return null;
  };

  // Normalizes optional Redux string fields, stripping NetEase's "-1" placeholder.
  // e.g. "-1" -> "", "  Album  " -> "Album"
  const sanitizeText = (value) => {
    if (value == null) return '';
    const text = String(value).trim();
    return text === '-1' ? '' : text;
  };

  // Normalizes cover artwork URLs and requests 512x512 thumbnails on NetEase CDN hosts so WinRT
  // fetches cover images quickly and does not reject protocol-relative `//` URLs.
  // e.g. "//p1.music.126.net/a.jpg" -> "https://p1.music.126.net/a.jpg?param=512y512"
  const normalizeCoverUrl = (raw) => {
    const url = sanitizeText(raw);
    if (!url) return '';
    let out = url;
    if (out.startsWith('//')) {
      out = 'https:' + out;
    } else if (out.startsWith('http://') && out.includes('music.126.net')) {
      out = 'https://' + out.slice('http://'.length);
    }
    if (
      (out.startsWith('http://') || out.startsWith('https://')) &&
      out.includes('music.126.net') &&
      !out.includes('?')
    ) {
      out += '?param=512y512';
    }
    return out;
  };

  // Extracts artist names from `curTrack.artists` (falling back to `playing.resourceArtists`).
  // e.g. [{name: "そらる"}, {name: "まふまふ"}] -> ["そらる", "まふまふ"]
  const extractArtists = (playing, track) => {
    const src =
      track && Array.isArray(track.artists) && track.artists.length > 0
        ? track.artists
        : Array.isArray(playing.resourceArtists)
          ? playing.resourceArtists
          : [];
    const out = [];
    for (const item of src) {
      if (typeof item === 'string' && item) {
        out.push(item);
      } else if (item && typeof item.name === 'string' && item.name) {
        out.push(item.name);
      }
    }
    return out;
  };

  const emitSnapshot = (store) => {
    try {
      const rootState = store.getState();
      const playing = rootState && rootState.playing;
      if (!playing) return;

      const track = playing.curTrack || {};
      const album = track.album || {};
      const playId = typeof playing.playId === 'string' ? playing.playId : '';
      if (playId && !state.lastPlayId) {
        state.lastPlayId = playId;
      }

      const isVoice = playing.resourceType === 'voice';
      const trackSpeed =
        typeof playing.playingSpeedTrack === 'number' && playing.playingSpeedTrack !== 1
          ? playing.playingSpeedTrack
          : playing.playingSpeed;
      const rawSpeed = isVoice ? playing.playingSpeed : (trackSpeed ?? playing.playingSpeedTrack);

      const snap = {
        play_id: playId || state.lastPlayId,
        track_id: track.id != null ? String(track.id) : '',
        title: sanitizeText(playing.resourceName || track.name),
        artists: extractArtists(playing, track),
        album_title: sanitizeText(album.name || album.albumName),
        album_artist: '',
        cover_url: normalizeCoverUrl(playing.resourceCoverUrl || album.picUrl),
        duration_ms: Number(track.duration || 0) || 0,
        playing_state: typeof playing.playingState === 'number' ? playing.playingState : null,
        playing_mode: typeof playing.playingMode === 'string' ? playing.playingMode : null,
        playing_speed: typeof rawSpeed === 'number' ? rawSpeed : null,
      };

      const serialized = JSON.stringify(snap);
      if (serialized !== state.lastSnapJson) {
        state.lastSnapJson = serialized;
        push('redux', 'redux.snapshot', snap);
      }
    } catch (_) {}
  };

  // Subscribes to Redux immediately if mounted, or polls every 500ms (up to 20s) on cold start.
  const bindRedux = () => {
    const store = findReduxStore();
    if (!store) return false;
    state.store = store;
    emitSnapshot(store);
    state.unsub = store.subscribe(() => emitSnapshot(store));
    return true;
  };

  if (!bindRedux()) {
    let attempts = 0;
    state.retryTimer = setInterval(() => {
      attempts++;
      if (bindRedux() || attempts >= 40) {
        clearInterval(state.retryTimer);
        state.retryTimer = null;
      }
    }, 500);
    return false;
  }

  return true;
})()
